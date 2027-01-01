// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic CPU and JIT regressions. No game files.
#include <array>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include "NDS.h"
#include "DSi.h"
#include "ARMJIT_Internal.h"
#include "ARMJIT_Global.h"
#include "Savestate.h"
#ifdef _WIN32
#include <thread>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace melonDS
{
// Keep fault-handler internals private while exercising the real rejection path.
struct JITRegressionAccess
{
    // Check the actual host view. A successful MapAtAddress and a populated
    // status table alone cannot distinguish a real mapping from a hole.
    static volatile u8* MapByte(NDS& ds, u32 cpu, u32 addr)
    {
        auto& memory = ds.JIT.Memory;
        ds.CurCPU = cpu;
        auto* states = cpu ? memory.MappingStatus7 : memory.MappingStatus9;
        if (!states[addr >> ARMJIT_Memory::PageShift] && !memory.MapAtAddress(addr))
            return nullptr;
        auto* ptr = static_cast<u8*>(cpu ? memory.FastMem7Start : memory.FastMem9Start) + addr;
#ifdef _WIN32
        MEMORY_BASIC_INFORMATION info {};
        if (!VirtualQuery(ptr, &info, sizeof(info)) || info.State != MEM_COMMIT || info.Protect != PAGE_READWRITE)
            throw std::runtime_error("fastmem page recorded as mapped without a writable host view");
#endif
        return ptr;
    }

    static bool RejectsDisabledFastmem(NDS& ds)
    {
        ARMJIT_Memory::FaultDescription fault {};
        fault.FaultPC = reinterpret_cast<u8*>(ds.JIT.JitBlocks9.at(0x02002000)->EntryPoint);
        if (!ds.JIT.JITCompiler.IsJITFault(fault.FaultPC))
            throw std::runtime_error("fault fixture is outside generated code");
        fault.EmulatedFaultAddr = 0xFFFFFFFF;
        return !ARMJIT_Memory::FaultHandler(fault, ds);
    }

    static const void* FastMemBase(const NDS& ds)
    {
        return ds.JIT.Memory.MemoryBase;
    }

    static bool AnyPageMapped(const NDS& ds, u32 cpu, u32 start, u32 size)
    {
        const auto& memory = ds.JIT.Memory;
        const auto* states = cpu ? memory.MappingStatus7 : memory.MappingStatus9;
        for (u32 offset = 0; offset < size; offset += ARMJIT_Memory::PageSize)
        {
            if (states[(start + offset) >> ARMJIT_Memory::PageShift])
                return true;
        }
        return false;
    }
};
}

namespace
{
using namespace melonDS;
constexpr u32 Code = 0x02002000;
std::string Context;
void Check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(Context + ": " + message);
}

struct Console
{
    std::unique_ptr<NDS> DS;
    NDS* Previous = NDS::Current;
    Console(bool jit, bool fastmem, bool folding = true, bool branches = true)
    {
        NDSArgs args;
        args.JIT = jit ? std::optional<JITArgs>(JITArgs{32, folding, branches, fastmem}) : std::nullopt;
        DS = std::make_unique<NDS>(std::move(args));
        NDS::Current = DS.get();
        DS->Reset();
        Check(DS->JIT.FastMemoryEnabled() == (jit && fastmem && ARMJIT_Memory::IsFastMemSupported()),
              "unexpected effective fastmem setting");
    }
    ~Console() { DS.reset(); NDS::Current = Previous; }
};

// Execute real guest instructions through the production CPU/JIT dispatcher.
// A terminal B . keeps execution in mapped RAM until the cycle target.
void Dispatch(NDS& ds, unsigned num, bool jit)
{
    ds.CurCPU = num;
    if (num)
    {
        ds.ARM7Timestamp = 0;
        ds.ARM7Target = 2048;
        if (jit) ds.ARM7.Execute<CPUExecuteMode::JIT>();
        else ds.ARM7.Execute<CPUExecuteMode::Interpreter>();
    }
    else
    {
        ds.ARM9Timestamp = 0;
        ds.ARM9Target = 2048;
        if (jit) ds.ARM9.Execute<CPUExecuteMode::JIT>();
        else ds.ARM9.Execute<CPUExecuteMode::Interpreter>();
    }
}

void Run(NDS& ds, unsigned num, bool jit, u32 entry, u32 flags = 0)
{
    ARM& cpu = num ? static_cast<ARM&>(ds.ARM7) : static_cast<ARM&>(ds.ARM9);
    for (unsigned i = 0; i < 15; ++i) cpu.R[i] = 0x20 + i;
    cpu.CPSR = 0xDF | flags;
    cpu.StopExecution = 0;
    cpu.Cycles = cpu.CodeCycles = cpu.DataCycles = 0;
    cpu.DataRegion = 0;
    cpu.JumpTo(entry);
    Dispatch(ds, num, jit);
}

void IRQReturn()
{
    constexpr u32 System = 0x4000005F; // ARM system mode, IRQ enabled, EQ true
    constexpr u32 SystemSP = 0x02010000;
    constexpr u32 Frame = 0x02018000;
    constexpr u32 Resume = Code + 0x100;
    constexpr u32 Words[] = {0x101, 0x202, 0x303, 0x404, 0x505, Resume};
    unsigned checks = 0, failures = 0;
    for (unsigned num : {0u, 1u})
    for (bool jit : {false, true})
    for (bool fastmem : {false, true})
    for (bool branches : {false, true})
    for (unsigned base : {4u, 13u})
    for (bool writeback : {false, true})
    {
        if (!jit && (fastmem || branches)) continue;
        Console c(jit, fastmem, true, branches);
        auto& ds = *c.DS;
        ARM& cpu = num ? static_cast<ARM&>(ds.ARM7) : static_cast<ARM&>(ds.ARM9);
        // LDMEQIA Rn{!}, {r0-r3, r12, pc}^ restores the saved status.
        // Only SP is banked across IRQ and system modes. R4 is the control.
        ds.ARM7Write32(Code, 0x08D0900F | (base << 16) | (u32(writeback) << 21));
        ds.ARM7Write32(Code + 4, 0xEAFFFFFE); // trap a skipped return
        ds.ARM7Write32(Resume, 0xE3A06077); // MOV r6,#0x77
        ds.ARM7Write32(Resume + 4, 0xEAFFFFFE);
        for (unsigned i = 0; i < std::size(Words); ++i)
            ds.ARM7Write32(Frame + 4 * i, Words[i]);

        for (unsigned pass = 0; pass < 3; ++pass)
        {
            Context = "ARM" + std::to_string(num ? 7 : 9) + " jit=" + std::to_string(jit)
                + " fastmem=" + std::to_string(ds.JIT.FastMemoryEnabled())
                + " branches=" + std::to_string(branches) + " base=r" + std::to_string(base)
                + " writeback=" + std::to_string(writeback) + " pass=" + std::to_string(pass);
            cpu.StopExecution = 0;
            cpu.Cycles = cpu.CodeCycles = cpu.DataCycles = 0;
            cpu.DataRegion = 0;
            cpu.UpdateMode(cpu.CPSR, System);
            cpu.CPSR = System;
            cpu.R[13] = SystemSP;
            cpu.R_IRQ[0] = Frame;
            cpu.R[4] = Frame;
            cpu.R[0] = cpu.R[1] = cpu.R[2] = cpu.R[3] = cpu.R[6] = cpu.R[12] = 0;
            cpu.TriggerIRQ();
            Check(cpu.ModeIs(0x12) && cpu.R[13] == Frame, "failed to enter IRQ");
            cpu.JumpTo(Code); // skip BIOS and enter the synthetic handler epilogue
            Dispatch(ds, num, jit);
            Check(cpu.CPSR == System && cpu.R[6] == 0x77, "failed to resume system mode");
            Check(cpu.R[0] == Words[0] && cpu.R[1] == Words[1] && cpu.R[2] == Words[2]
                && cpu.R[3] == Words[3] && cpu.R[12] == Words[4], "incorrect register loads");
            if (jit) Check((num ? ds.JIT.JitBlocks7 : ds.JIT.JitBlocks9).count(Code), "handler did not compile");
            const u32 delta = writeback ? sizeof(Words) : 0;
            ++checks;
            if (cpu.R[13] != SystemSP || cpu.R_IRQ[0] != Frame + (base == 13 ? delta : 0)
                || cpu.R[4] != Frame + (base == 4 ? delta : 0))
            {
                ++failures;
                std::printf("%s: system SP=%08X IRQ SP=%08X r4=%08X\n",
                            Context.c_str(), cpu.R[13], cpu.R_IRQ[0], cpu.R[4]);
            }
        }
    }
    std::printf("IRQ return: %u of %u writeback checks failed\n", failures, checks);
    Context = "IRQ return";
    Check(!failures, "LDM wrote back to the wrong register bank");
}

void Literals()
{
    unsigned cases = 0;
    for (bool jit : {false, true})
    for (bool fastmem : {false, true})
    for (bool folding : {false, true})
    for (bool branches : {false, true})
    for (unsigned num : {0u, 1u})
    for (u32 alignment : {0u, 2u})
    {
        Context = "literal jit=" + std::to_string(jit) + " fastmem=" + std::to_string(fastmem)
            + " folding=" + std::to_string(folding) + " branches=" + std::to_string(branches)
            + " cpu=" + std::to_string(num) + " align=" + std::to_string(alignment);
        Console c(jit, fastmem, folding, branches);
        auto& ds = *c.DS;
        const u32 entry = Code + alignment;
        const u32 literal = Code + 0x100;
        ds.ARM7Write16(entry, 0x4800 | ((literal - ((entry + 4) & ~3u)) / 4)); // LDR r0,[pc,#imm]
        ds.ARM7Write16(entry + 2, 0xE7FE); // B .
        ds.ARM7Write32(literal, 0x11223344);
        const auto verify = [&](u32 expected) {
            for (int pass = 0; pass < 2; ++pass) // compilation, then native dispatch
            {
                Run(ds, num, jit, entry | 1);
                Check((num ? ds.ARM7.R[0] : ds.ARM9.R[0]) == expected, "Thumb literal returned stale/unaligned data");
                Check((num ? ds.ARM7.R[1] : ds.ARM9.R[1]) == 0x21, "Thumb load damaged an unrelated register");
            }
            ++cases;
        };
        verify(0x11223344);
        ds.ARM7Write32(literal, 0x55667788);
        verify(0x55667788);
        ds.ARM7Write16(literal + 2, 0x99AA);
        verify(0x99AA7788);
        ds.ARM7Write8(literal, 0xCC);
        verify(0x99AA77CC);
        // Round-trip production CPU serialization and RAM. Full console loads
        // also touch frontend devices (microphone), covered by game replays.
        Savestate saved;
        saved.Section("RAM.");
        saved.VarArray(ds.MainRAM, MainRAMMaxSize);
        ds.ARM9.DoSavestate(&saved);
        ds.ARM7.DoSavestate(&saved);
        saved.Finish();
        Check(!saved.Error, "save failed");
        ds.ARM7Write32(literal, 0xDEADBEEF);
        verify(0xDEADBEEF);
        Savestate loaded(saved.Buffer(), saved.Length(), false);
        loaded.Section("RAM.");
        loaded.VarArray(ds.MainRAM, MainRAMMaxSize);
        ds.ARM9.DoSavestate(&loaded);
        ds.ARM7.DoSavestate(&loaded);
        Check(!loaded.Error, "reload failed");
        ds.JIT.Reset();
        verify(0x99AA77CC);
    }
    std::printf("JIT literals: %u value checks, each compilation + cached execution\n", cases);
}

void Invalidation()
{
    unsigned cases = 0;
    for (bool fastmem : {false, true})
    for (unsigned num : {0u, 1u})
    for (unsigned width : {1u, 2u, 4u})
    {
        Console c(true, fastmem);
        Context = "invalidation cpu=" + std::to_string(num) + " width=" + std::to_string(width);
        auto& ds = *c.DS;
        const u32 other = Code + 0x40; // Same 512-byte range, disjoint 16-byte granule.
        for (u32 addr : {Code, other})
        {
            ds.ARM7Write32(addr, 0xE3A00001); // MOV r0,#1
            ds.ARM7Write32(addr + 4, 0xEAFFFFFE);
            Run(ds, num, true, addr);
            Run(ds, num, true, addr);
        }
        auto& blocks = num ? ds.JIT.JitBlocks7 : ds.JIT.JitBlocks9;
        Check(blocks.count(Code) && blocks.count(other), "fixtures did not compile");
        JitBlock* retained = blocks.at(other);
        if (width == 1) ds.ARM7Write8(Code, 2);
        else if (width == 2) ds.ARM7Write16(Code, 2);
        else ds.ARM7Write32(Code, 0xE3A00002);
        Check(!blocks.count(Code), "overlapping code was not invalidated");
        Check(blocks.count(other) && blocks.at(other) == retained, "disjoint block unnecessarily invalidated");
        Run(ds, num, true, Code);
        Check((num ? ds.ARM7.R[0] : ds.ARM9.R[0]) == 2, "modified instruction was not executed");
        Run(ds, num, true, other);
        Check((num ? ds.ARM7.R[0] : ds.ARM9.R[0]) == 1, "retained block changed behavior");
        ++cases;
    }
    std::printf("JIT invalidation: %u overlapping/disjoint byte, halfword and word cases\n", cases);
}

std::array<u32, 16> Registers(NDS& ds, unsigned num)
{
    ARM& cpu = num ? static_cast<ARM&>(ds.ARM7) : static_cast<ARM&>(ds.ARM9);
    std::array<u32, 16> result;
    std::copy(cpu.R, cpu.R + 15, result.begin());
    result[15] = cpu.CPSR;
    return result;
}

void BranchLayout(bool farCode, unsigned& cases)
{
    // Exhaust the small static pool so the normal allocator must use dynamic
    // code memory, reproducing the far-call layout from the Intel Mac report.
    struct CodeReservations
    {
        std::array<void*, 4> Memory {};
        explicit CodeReservations(bool reserve)
        {
#ifdef ARCHITECTURE_x86_64
            if (reserve)
                for (auto& p : Memory) p = ARMJIT_Global::AllocateCodeMem();
#endif
        }
        ~CodeReservations()
        {
            for (auto p : Memory) if (p) ARMJIT_Global::FreeCodeMem(p);
        }
    } reservations(farCode);
    for (bool fastmem : {false, true})
    for (bool branches : {false, true})
    for (unsigned num : {0u, 1u})
    for (u32 cond = 0; cond < 14; ++cond)
    {
        u32 flags = 0;
        while (ARM::ConditionTable[cond] & (1u << (flags >> 28))) flags += 1u << 28;
        std::array<u32, 16> reference;
        for (bool jit : {false, true})
        {
            Context = "branch cond=" + std::to_string(cond) + " cpu=" + std::to_string(num)
                + " jit=" + std::to_string(jit) + " dynamic=" + std::to_string(farCode)
                + " fastmem=" + std::to_string(fastmem) + " branches=" + std::to_string(branches);
            Console c(jit, fastmem, true, branches);
            auto& ds = *c.DS;
            // Dirty all general registers before a skipped conditional PC write.
            // Its emitted exit must spill them and can exceed a short Jcc.
            for (u32 i = 0; i < 15; ++i)
                ds.ARM7Write32(Code + i * 4, 0xE2800001 | (i << 16) | (i << 12));
            ds.ARM7Write32(Code + 60, (cond << 28) | 0x01B0F719); // MOV{cond}S pc,r9,lsl r7
            ds.ARM7Write32(Code + 64, 0xE2800003); // ADD r0,r0,#3
            ds.ARM7Write32(Code + 68, 0xEAFFFFFE);
            for (int pass = 0; pass < 3; ++pass)
            {
                Run(ds, num, jit, Code, flags);
                const auto actual = Registers(ds, num);
                Check(actual[0] == 0x24 && actual[14] == 0x2F, "conditional guest did not reach expected end");
                if (!jit) reference = actual;
                else Check(actual == reference, "conditional PC write differs from interpreter");
            }
            ++cases;
        }
    }
}

#ifdef ARCHITECTURE_ARM64
extern "C" void ARM_Ret();

void Multiply()
{
    Context = "ARM64 multiply";
    Console console(true, false);
    auto& ds = *console.DS;
    ds.JIT.SetMaxBlockSize(1);
    unsigned cases = 0, timing = 0, flags = 0, results = 0;
    for (unsigned num : {0u, 1u})
    {
        ds.CurCPU = num;
        ARM& cpu = num ? static_cast<ARM&>(ds.ARM7) : static_cast<ARM&>(ds.ARM9);
        auto& blocks = num ? ds.JIT.JitBlocks7 : ds.JIT.JitBlocks9;
        auto check = [&](u32 op, u32 value, u32 cpsr, bool upper = false) {
            const bool thumb = op == 0x4348; // MUL r0,r1
            const u32 addr = Code + 16 * cases++ + (upper ? 2 : 0);
            if (thumb) ds.ARM7Write16(addr, op);
            else ds.ARM7Write32(addr, op);
            auto prepare = [&] {
                // Thumb timing depends on the old destination. ARM uses Rs.
                cpu.R[0] = thumb ? value : 3;
                cpu.R[1] = thumb ? 3 : value;
                cpu.R[2] = 0xFFFFFFFE;
                cpu.R[3] = 1;
                cpu.CPSR = 0xDF | cpsr;
                cpu.JumpTo(addr | u32(thumb));
                cpu.Cycles = 0;
            };

            // CompileBlock interprets one instruction. Replay that same input
            // through its cached code, including conditional skips.
            prepare();
            ds.JIT.CompileBlock(&cpu);
            const auto cycles = cpu.Cycles;
            const auto status = cpu.CPSR;
            const std::array<u32, 4> regs {cpu.R[0], cpu.R[1], cpu.R[2], cpu.R[3]};
            prepare();
            ARM_Dispatch(&cpu, blocks.at(addr)->EntryPoint);
            const bool wrongResult = !std::equal(regs.begin(), regs.end(), cpu.R);
            if ((cycles != cpu.Cycles || status != cpu.CPSR || wrongResult) && timing + flags + results < 6)
                std::printf("ARM%u op=%08x input=%08x cycles=%d/%d CPSR=%08x/%08x (JIT/interpreter)\n",
                            num ? 7 : 9, op, value, cpu.Cycles, cycles, cpu.CPSR, status);
            timing += cycles != cpu.Cycles;
            flags += status != cpu.CPSR;
            results += wrongResult;
        };

        // Either all zeroes or all ones in the remaining bytes can stop an
        // ARM7 signed multiply. Unsigned and Thumb multiplies only stop on zeroes.
        for (u32 value : {0u, 1u, 0xFFu, 0x100u, 0xFFFFu, 0x10000u, 0xFFFFFFu, 0x1000000u,
                          0x7FFFFFFFu, 0x80000000u, 0xFEFFFFFFu, 0xFF000000u, 0xFFFEFFFFu,
                          0xFFFF0000u, 0xFFFFFEFFu, 0xFFFFFF00u, 0xFFFFFFFFu})
        {
            for (u32 op : {0xE0020190u, 0xE0223190u, // MUL, MLA
                           0xE0832190u, 0xE0A32190u, // UMULL, UMLAL
                           0xE0C32190u, 0xE0E32190u}) // SMULL, SMLAL
            {
                check(op, value, 0xF0000000);
                op |= 1 << 20; // S
                check(op, value, 0x30000000);
                check(op & 0x0FFFFFFF, value, 0x40000000); // EQ passes, carry clear
                check(op & 0x0FFFFFFF, value, 0x30000000); // EQ fails, carry set
            }
            for (bool upper : {false, true})
                check(0x4348, value, 0x30000000, upper);
        }
    }
    std::printf("ARM64 multiply: %u checks, %u timing, %u flag and %u result mismatches\n",
                cases, timing, flags, results);
    Check(!timing && !flags && !results, "multiply differs from interpreter");
}

// Call the same generated helpers as register branches, with no other guest
// instructions contributing cycles. Compare to the interpreter's refill (#2813).
void RegisterBranchCycles()
{
    Context = "ARM64 register branch timing (#2813)";
    Console console(true, false);
    auto& ds = *console.DS;
    auto& jit = ds.JIT;
    auto& emitter = jit.JITCompiler;
    ds.ARM9.ITCMSize = 0x8000;
    ds.ARM9.MemTimings[0x02000][0] = 0xFF; // Cached
    ds.ARM9.MemTimings[0x02001][0] = 7;    // Uncached
    unsigned cases = 0, failures = 0;
    for (unsigned num : {0u, 1u})
    {
        ds.CurCPU = num;
        ARM& cpu = num ? static_cast<ARM&>(ds.ARM7) : static_cast<ARM&>(ds.ARM9);
        for (unsigned kind : {0u, 1u, 2u}) // Exchange, force ARM, force Thumb
        {
            jit.JitEnableWrite();
            auto entry = reinterpret_cast<JitBlockEntry>(emitter.GetRXPtr());
            emitter.LoadReg(0, Arm64Gen::W0);
            emitter.BL((num ? emitter.JumpToFuncs7 : emitter.JumpToFuncs9)[kind]);
            emitter.QuickTailCall(Arm64Gen::X0, ARM_Ret);
            emitter.FlushIcache();
            jit.JitEnableExecute();

            // Include both Thumb alignments, cache-line crossings and the ITCM edge.
            for (u32 base : {0x00007FE0u, 0x02000000u, 0x02000FE0u, 0x02001000u, 0x03000000u})
            for (u32 addr = base; addr < base + 32; ++addr)
            {
                const bool thumb = kind == 0 ? (addr & 1) != 0 : kind == 2;
                const u32 target = (addr & ~1u) | u32(thumb);
                // Start in the opposite mode for BX, keep the mode for the other helpers.
                const bool startThumb = kind == 0 ? !thumb : thumb;
                const u32 cpsr = startThumb ? 0xFF : 0xDF;
                cpu.CPSR = cpsr;
                cpu.Cycles = 1;
                cpu.JumpTo(target);
                const auto expectedPC = cpu.R[15];
                const auto expectedCPSR = cpu.CPSR;
                const auto expectedCycles = cpu.Cycles;
                const auto expectedTiming = num ? cpu.CodeCycles : ds.ARM9.RegionCodeCycles;
                const auto expectedRegion = cpu.CodeRegion;

                cpu.CPSR = cpsr;
                cpu.Cycles = 1;
                cpu.R[0] = addr;
                cpu.R[15] = 0;
                if (num)
                {
                    cpu.CodeCycles = -1;
                    cpu.CodeRegion = ~0u;
                }
                else
                    ds.ARM9.RegionCodeCycles = -1;
                ARM_Dispatch(&cpu, entry);
                ++cases;
                const auto timing = num ? cpu.CodeCycles : ds.ARM9.RegionCodeCycles;
                if (cpu.R[15] != expectedPC || cpu.CPSR != expectedCPSR || cpu.Cycles != expectedCycles ||
                    timing != expectedTiming || (num && cpu.CodeRegion != expectedRegion))
                {
                    if (failures++ < 4)
                        std::printf("ARM%u kind=%u addr=%08x cycles=%d/%d timing=%d/%d (JIT/interpreter)\n",
                                    num ? 7 : 9, kind, addr, cpu.Cycles, expectedCycles, timing, expectedTiming);
                }
            }
        }
    }
    std::printf("ARM64 register branches: %u of %u mismatches\n", failures, cases);
    Check(!failures, "register branch differs from JumpTo");
}

void ConditionalCycles()
{
    Context = "ARM64 conditional instruction timing (#2813)";
    Console console(true, false);
    auto& ds = *console.DS;
    ds.JIT.SetMaxBlockSize(1);
    u32 addr = Code;
    for (unsigned num : {0u, 1u})
    {
        ds.CurCPU = num;
        ARM& cpu = num ? static_cast<ARM&>(ds.ARM7) : static_cast<ARM&>(ds.ARM9);
        auto& blocks = num ? ds.JIT.JitBlocks7 : ds.JIT.JitBlocks9;
        for (u32 op : {0x02800001u, // ADDEQ r0,r0,#1
                       0x01A0F00Eu, // MOVEQ pc,lr
                       0x012FFF1Eu, // BXEQ lr
                       0x0A000000u, // BEQ pc+8
                       0x0000D002u, // Thumb BEQ pc+8
                       0x0F000000u}) // SWIEQ (interpreter fallback)
        for (bool pass : {false, true})
        {
            if (pass && op == 0x0F000000) continue; // Only test skipping the exception.
            const bool thumb = op == 0xD002;
            addr += 16;
            ds.ARM7Write32(addr, op);
            auto prepare = [&] {
                cpu.CPSR = 0xDF | (u32(pass) << 30);
                cpu.R[0] = 1;
                cpu.R[14] = addr + 8;
                cpu.JumpTo(addr | u32(thumb));
                cpu.Cycles = 0;
            };

            // The compiler interprets the block once to collect its timings.
            prepare();
            ds.JIT.CompileBlock(&cpu);
            const auto expected = cpu.Cycles;
            const auto pc = cpu.R[15];
            prepare();
            ARM_Dispatch(&cpu, blocks.at(addr)->EntryPoint);
            if (cpu.Cycles != expected || cpu.R[15] != pc)
            {
                std::printf("ARM%u op=%08x pass=%d cycles=%d/%d PC=%08x/%08x (JIT/interpreter)\n",
                            num ? 7 : 9, op, pass, cpu.Cycles, expected, cpu.R[15], pc);
                Check(false, "conditional instruction differs from interpreter");
            }
        }
    }
}
#endif

void Branches()
{
#ifdef ARCHITECTURE_ARM64
    ConditionalCycles();
    RegisterBranchCycles();
#endif
    Context = "changing maximum block size (#2654)";
    for (bool branches : {false, true})
    {
        Console c(true, true, !branches, branches);
        auto& jit = c.DS->JIT;
        const bool fastmem = jit.FastMemoryEnabled();
        jit.SetMaxBlockSize(8);
        Check(jit.GetMaxBlockSize() == 8, "block size did not change");
        Check(jit.BranchOptimizationsEnabled() == branches, "changed branch optimizations");
        Check(jit.LiteralOptimizationsEnabled() == !branches, "changed literal optimizations");
        Check(jit.FastMemoryEnabled() == fastmem, "changed fast memory");
    }

    unsigned cases = 0;
    for (bool farCode : {true, false}) BranchLayout(farCode, cases);
    std::printf("JIT branches: %u interpreter/JIT runs, 3 executions each, 14 conditions\n", cases);
}

// Both consoles execute the same addresses with different code and RAM.
// The cached loads/stores must use the calling thread's console (#2135).
void ExerciseInstance(NDS& ds, u32 tag)
{
    constexpr u32 data = 0x02000000;
    Check(NDS::Current == &ds, "wrong current console");
    ds.ARM7Write32(Code,      0xE3A01402);       // MOV r1,#0x02000000
    ds.ARM7Write32(Code + 4,  0xE5910000);       // LDR r0,[r1]
    ds.ARM7Write32(Code + 8,  0xE2800000 | tag); // ADD r0,r0,#tag
    ds.ARM7Write32(Code + 12, 0xE5810004);       // STR r0,[r1,#4]
    ds.ARM7Write32(Code + 16, 0xEAFFFFFE);       // B .
    for (unsigned num : {0u, 1u})
    {
        for (u32 pass = 0; pass < 32; ++pass)
        {
            const u32 value = (tag << 16) + 32 * num + pass;
            ds.ARM7Write32(data, value);
            Run(ds, num, true, Code);
            Check(ds.ARM7Read32(data + 4) == value + tag, "incorrect JIT memory result");
        }
        Check((num ? ds.JIT.JitBlocks7 : ds.JIT.JitBlocks9).count(Code), "guest did not compile");
    }
}

void Instances()
{
#ifdef _WIN32
    // Four consoles fit in the static pool. Subsequent ones need VirtualAlloc.
    Context = "dynamic JIT code allocation";
    std::array<void*, 5> slices {};
    for (auto& slice : slices)
    {
        slice = ARMJIT_Global::AllocateCodeMem();
        Check(slice != nullptr, "code allocation failed");
    }
    for (auto slice : slices)
        ARMJIT_Global::FreeCodeMem(slice);
    MEMORY_BASIC_INFORMATION info {};
    Check(VirtualQuery(slices.back(), &info, sizeof(info)) && info.State == MEM_FREE,
          "dynamic code memory was not released");
#endif
    for (bool fastmem : {true, false})
    {
        Context = "concurrent JIT instances fastmem=" + std::to_string(fastmem);
        std::future<void> worker;
        std::promise<void> start;
        worker = std::async(std::launch::async, [fastmem, ready = start.get_future()] {
            Console second(true, fastmem);
            second.DS->RunFrame();
            ready.wait();
            ExerciseInstance(*second.DS, 2);
        });
        Console first(true, fastmem);
        first.DS->RunFrame();
        start.set_value();
        ExerciseInstance(*first.DS, 1);
        worker.get();
        // Force new faults after the other console released its mappings.
        first.DS->JIT.Reset();
        first.DS->JIT.SetFastMemory(fastmem);
        ExerciseInstance(*first.DS, 3);
    }
    std::puts("Concurrent JIT instances and surviving console passed");
}

// Upstream #2789. Exercise the firmware loader's delayed 16 -> 4 MiB
// switch with existing host mappings on both CPUs, without booting a NAND.
void DSiRAMMapping()
{
    if (!ARMJIT_Memory::IsFastMemSupported()) return;
    Context = "DSi RAM mirrors";
    DSiArgs args;
    args.JIT = JITArgs{32, true, true, true};
    auto ds = std::make_unique<DSi>(std::move(args));
    // Reset the CPUs and RAM without invoking frontend camera callbacks.
    ds->SCFG_BIOS = 0x0101;
    ds->SCFG_EXT[0] = 0x8307F100;
    ds->SCFG_EXT[1] = 0x93FFFB06;
    ds->NDS::Reset();
    Check(ds->JIT.FastMemoryEnabled(), "fastmem disabled");
    constexpr u32 addr = 0x027FEFBC;
    constexpr u32 ext = 0x04004008;
    constexpr u32 sync = 0x04000180;
    const auto checkViews = [&](u32 mask) {
        Check(ds->MainRAMMask == mask, "unexpected RAM size");
        for (u32 cpu : {1u, 0u})
        {
            Context = "DSi RAM mask=" + std::to_string(mask) + " CPU=" + std::to_string(cpu);
            ds->MainRAM[addr & 0xFFFFFF] = 0x16;
            ds->MainRAM[addr & 0x3FFFFF] = 0x04;
            volatile u8* view = JITRegressionAccess::MapByte(*ds, cpu, addr);
            Check(view && *view == ds->MainRAM[addr & mask], "stale main RAM mirror");
            *view = 0xAB;
            Check(ds->MainRAM[addr & mask] == 0xAB, "write reached wrong main RAM backing");
        }
    };
    checkViews(0xFFFFFF);
    ds->ARM7IOWrite16(sync, 0x0500);
    ds->ARM9IOWrite16(sync, 0x0500);
    ds->ARM9.R[15] = 0x023FEED0;
    const u32 original = ds->SCFG_EXT[0];
    ds->ARM9IOWrite32(ext, original & ~0xC000u);
    checkViews(0xFFFFFF); // Still pending until ARM7 finishes its copy.
    ds->ARM7IOWrite16(sync, 0);
    checkViews(0x3FFFFF);
    ds->ARM9IOWrite32(ext, original);
    checkViews(0xFFFFFF);
    std::puts("JIT DSi main RAM resize and mirrors passed");
}

void DTCMMapping()
{
    Console c(true, true);
    auto& ds = *c.DS;
    if (!ds.JIT.FastMemoryEnabled()) return;
    Context = "DTCM fastmem";
    constexpr u32 base = 0x02400000; // Start of a main RAM mirror.
    constexpr u32 moved = 0x02810000;
    auto& arm = ds.ARM9;
    const auto enable = [&](bool on) {
        arm.CP15Write(0x100, (arm.CP15Control & ~(1u << 16)) | (u32(on) << 16));
    };
    const auto check = [&](u32 cpu, u32 addr, u8* backing) {
        auto* view = JITRegressionAccess::MapByte(ds, cpu, addr);
        Check(view != nullptr, "mapping failed");
        *backing = 0x35;
        Check(*view == 0x35, "wrong read backing");
        *view = 0x7A;
        Check(*backing == 0x7A, "wrong write backing");
    };
    const auto ram = [&](u32 addr) { return ds.MainRAM + (addr & ds.MainRAMMask); };
    enable(false);
    check(0, base, ram(base));
    arm.CP15Write(0x910, base | 10); // 16 KiB
    enable(true);
    check(0, base + DTCMPhysicalSize, ram(base + DTCMPhysicalSize));
    check(0, base, arm.DTCM);
    check(0, base + 0x3FFF, arm.DTCM + 0x3FFF);
    check(1, base, ram(base));

    Savestate saved;
    arm.CP15DoSavestate(&saved);
    saved.Finish();
    Check(!saved.Error, "save failed");
    arm.CP15Write(0x910, moved | 12); // 32 KiB mirrors the same physical memory twice.
    check(0, base, ram(base));
    check(0, moved - 1, ram(moved - 1));
    check(0, moved, arm.DTCM);
    check(0, moved + DTCMPhysicalSize, arm.DTCM);
    check(0, moved + 2 * DTCMPhysicalSize, ram(moved + 2 * DTCMPhysicalSize));
    enable(false);
    check(0, moved, ram(moved));
    arm.DTCM[0] = 0;
    Savestate loaded(saved.Buffer(), saved.Length(), false);
    arm.CP15DoSavestate(&loaded);
    Check(!loaded.Error && arm.DTCMBase == base && arm.DTCM[0] == 0x7A, "reload failed");
    check(0, base, arm.DTCM);
    ds.JIT.Reset();
    check(0, base, arm.DTCM);

    // A sub-window must never expose the rest of the 16 KiB physical block.
    for (u32 size : {0x1000u, 0x2000u})
    {
        const u32 start = moved + size;
        arm.CP15Write(0x910, start | (size == 0x1000 ? 6 : 8));
        if (size < ARMJIT_Memory::PageSize)
        {
            Check(!JITRegressionAccess::MapByte(ds, 0, start), "sub-page DTCM should use slow access");
            continue;
        }
        check(0, start, arm.DTCM + size);
        check(0, start - 1, ram(start - 1));
        check(0, start + size, ram(start + size));
    }
    // The exclusive end of this window is 2^32, outside the u32 range.
    arm.CP15Write(0x910, 0xFFFFC000u | 10);
    check(0, 0xFFFFFFFFu, arm.DTCM + 0x3FFF);
    enable(false);
    check(0, moved, ram(moved));
    std::puts("JIT DTCM mapping, mirrors, remap, restore and reset passed");
}

#ifdef _WIN32
// Windows dispatches access violations process-wide, even on threads without
// an emulated console. Bracket the production handler with two test handlers.
enum class ProbeState { Idle, Armed, Dispatched, Forwarded };
thread_local ProbeState Probe = ProbeState::Idle;
const ULONG_PTR ProbeArgs[] = {0, reinterpret_cast<ULONG_PTR>(&ProbeArgs)};

bool IsProbe(const EXCEPTION_RECORD& record)
{
    return record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
           record.NumberParameters == 2 && record.ExceptionInformation[0] == ProbeArgs[0] &&
           record.ExceptionInformation[1] == ProbeArgs[1];
}

LONG CALLBACK WatchDispatch(EXCEPTION_POINTERS* info)
{
    const auto& record = *info->ExceptionRecord;
    if (Probe == ProbeState::Dispatched && record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
    {
        // A fault inside the handler would recurse. Stop only this CTest process.
        constexpr char message[] = "JIT windows-faults FAILED: secondary access violation before forwarding\n";
        DWORD written;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), message, sizeof(message) - 1, &written, nullptr);
        TerminateProcess(GetCurrentProcess(), 83);
    }
    if (Probe == ProbeState::Armed && IsProbe(record))
        Probe = ProbeState::Dispatched;
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG CALLBACK ReceiveProbe(EXCEPTION_POINTERS* info)
{
    if (Probe != ProbeState::Dispatched || !IsProbe(*info->ExceptionRecord))
        return EXCEPTION_CONTINUE_SEARCH;
    Probe = ProbeState::Forwarded;
    return EXCEPTION_CONTINUE_EXECUTION;
}

bool ForwardedProbe()
{
    Probe = ProbeState::Armed;
    RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 2, ProbeArgs);
    const bool forwarded = Probe == ProbeState::Forwarded;
    Probe = ProbeState::Idle;
    return forwarded;
}

void CheckWindowsForwarding(bool jit, bool fastmem)
{
    Context = !jit ? "interpreter" : fastmem ? "JIT with fastmem requested" : "JIT without fastmem";
    std::printf("Windows exception forwarding (#2804), %s\n", Context.c_str());
    Console c(jit, fastmem);
    auto* first = AddVectoredExceptionHandler(1, WatchDispatch);
    auto* last = AddVectoredExceptionHandler(0, ReceiveProbe);
    Check(first && last, "could not install test exception handlers");
    const bool mainForwarded = ForwardedProbe();
    bool forwarded = false;
    std::thread worker([&] {
        forwarded = NDS::Current == nullptr && ForwardedProbe();
    });
    worker.join();
    RemoveVectoredExceptionHandler(last);
    RemoveVectoredExceptionHandler(first);
    Check(mainForwarded, "unrelated fault on the emulation thread was lost");
    Check(forwarded, "worker without a current console failed to forward the fault");
}

void WindowsFaults()
{
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    CheckWindowsForwarding(false, false);
    CheckWindowsForwarding(true, false);
    CheckWindowsForwarding(true, true);
    std::puts("Windows forwarded unrelated access violations on both threads in all three modes");
}
#endif

void CurrentConsoleLifetime()
{
    Context = "current console lifetime (#2804)";
    Console first(true, false);
    {
        Console second(true, false);
        first.DS->RunFrame();
        Check(NDS::Current == first.DS.get(), "RunFrame did not select the first console");
        // Check before the fixture destructor restores the previous thread-local value.
        second.DS.reset();
        Check(NDS::Current == first.DS.get(), "destroying another console cleared the active one");
    }
    {
        Console second(true, false);
        second.DS.reset();
        Check(NDS::Current == nullptr, "destroyed console is still current");
    }
    std::puts("Current console preserved on unrelated teardown and cleared on own teardown");
}

void ShutdownWithActiveMappings()
{
    Context = "JIT shutdown with active fastmem mappings (#2537)";
    constexpr u32 mirror = 0x02400000;
    constexpr u32 dtcm = 0x02410000; // Mid-mirror 16 KiB hole splits MainRAM into prefix + tail.
    const auto prepare = [](NDS& ds) {
        auto& arm = ds.ARM9;
        arm.CP15Write(0x910, dtcm | 10); // 16 KiB
        arm.CP15Write(0x100, arm.CP15Control | (1u << 16));
        Check(JITRegressionAccess::MapByte(ds, 0, mirror) != nullptr, "ARM9 main RAM map failed");
        Check(JITRegressionAccess::MapByte(ds, 0, dtcm) != nullptr, "ARM9 DTCM map failed");
        Check(JITRegressionAccess::MapByte(ds, 1, mirror) != nullptr, "ARM7 main RAM map failed");

        // Populate JitBlocks9, JitBlocks7 and RestoreCandidates before teardown.
        ds.ARM7Write32(Code, 0xE3A00001); // MOV r0,#1
        ds.ARM7Write32(Code + 4, 0xEAFFFFFE);
        Run(ds, 0, true, Code);
        Run(ds, 1, true, Code);
        ds.ARM7Write32(Code, 0xE3A00002); // Moves compiled blocks into RestoreCandidates.
        Run(ds, 0, true, Code);
        Run(ds, 1, true, Code);
    };

    // Unmapping must rely on the hole recorded in each Mapping, never ARM9's DTCM fields.
    {
        Console c(true, true);
        auto& ds = *c.DS;
        if (!ds.JIT.FastMemoryEnabled()) return;
        prepare(ds);
        ds.ARM9.DTCMBase = dtcm + 0x10000;
        ds.ARM9.DTCMMask = 0xFFFFC000u;
        ds.JIT.Memory.Reset();
        Check(!JITRegressionAccess::AnyPageMapped(ds, 0, mirror, 0x400000),
              "ARM9 pages stayed mapped after Memory.Reset with mutated DTCM fields");
        Check(!JITRegressionAccess::AnyPageMapped(ds, 1, mirror, 0x400000),
              "ARM7 pages stayed mapped after Memory.Reset");
    }

    // Destroy the console directly with active DTCM, split MainRAM and compiled blocks.
    const void* base = nullptr;
    {
        Console c(true, true);
        auto& ds = *c.DS;
        base = JITRegressionAccess::FastMemBase(ds);
        prepare(ds);
        c.DS.reset();
    }
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION info {};
    Check(VirtualQuery(base, &info, sizeof(info)) && info.State == MEM_FREE,
          "fastmem reservation was not released during console teardown");
#else
    (void)base;
#endif
    std::puts("JIT shutdown with active DTCM-split fastmem mappings passed");
}

void Faults()
{
    CurrentConsoleLifetime();
    DTCMMapping();
    ShutdownWithActiveMappings();
    DSiRAMMapping();
    {
        Console c(true, false);
        // This is a real code address with an intentionally invalid guest fault
        // address. The fastmem-off guard must reject it before touching tables.
        c.DS->ARM7Write32(Code, 0xE3A00001);
        c.DS->ARM7Write32(Code + 4, 0xEAFFFFFE);
        Run(*c.DS, 0, true, Code);
        Check(JITRegressionAccess::RejectsDisabledFastmem(*c.DS), "fastmem-off fault was claimed");
    }
#ifndef _WIN32
    for (bool previousHandler : {false, true})
    {
        const pid_t child = fork();
        Check(child >= 0, "fork failed");
        if (child == 0)
        {
            signal(SIGSEGV, previousHandler ? +[](int) { _exit(0); } : SIG_DFL);
            Console c(true, false);
            raise(SIGSEGV); // Non-access signal must reach the previous/default handler.
            _exit(2);
        }
        int status = 0;
        Check(waitpid(child, &status, 0) == child, "waitpid failed");
        if (previousHandler) Check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "previous signal handler was not called");
        else Check(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "default signal action was not restored");
    }
    std::puts("JIT faults: fastmem-off rejection and POSIX previous/default handler tests passed");
#else
    std::puts("JIT faults: fastmem-off rejection passed; POSIX signal tests require macOS/Linux");
#endif
}
}

int RunJITRegressionTests(const char* group)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    try
    {
        if (!std::strcmp(group, "literals")) Literals();
        else if (!std::strcmp(group, "invalidation")) Invalidation();
        else if (!std::strcmp(group, "branches")) Branches();
        else if (!std::strcmp(group, "instances")) Instances();
        else if (!std::strcmp(group, "faults")) Faults();
        else if (!std::strcmp(group, "irq-return")) IRQReturn();
#ifdef ARCHITECTURE_ARM64
        else if (!std::strcmp(group, "multiply")) Multiply();
#endif
#ifdef _WIN32
        else if (!std::strcmp(group, "windows-faults")) WindowsFaults();
#endif
        else throw std::runtime_error("unknown JIT test group");
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "JIT %s FAILED: %s\n", group, e.what());
        return 1;
    }
}
