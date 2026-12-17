/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#ifndef GPU_H
#define GPU_H

#include <memory>
#include <string>
#include <vector>

#include "GPU2D.h"
#include "GPU3D.h"
#include "VRAMDisplayRow.h"
#include "NonStupidBitfield.h"
#include "RendererDebug.h"
#include "RendererSettings.h"
#include "TextureScalingDebug.h"

namespace melonDS
{
class GPU3D;
class ARMJIT;
class LCDRouteShadow;
class VRAMDisplayAuthority;
class CaptureCopyTracker;

static constexpr u32 VRAMDirtyGranularity = 512;
class MovieDetector;
class GPU;

template <u32 Size, u32 MappingGranularity>
struct VRAMTrackingSet
{
    u16 Mapping[Size / MappingGranularity];

    const u32 VRAMBitsPerMapping = MappingGranularity / VRAMDirtyGranularity;

    void Reset()
    {
        for (u32 i = 0; i < Size / MappingGranularity; i++)
        {
            // this is not a real VRAM bank
            // so it will always be a mismatch => the bank will be completely invalidated
            Mapping[i] = 0x8000;
        }
    }
    NonStupidBitField<Size/VRAMDirtyGranularity> DeriveState(const u32* currentMappings, GPU& gpu);
};

class Renderer;

class GPU
{
public:
    MovieDetector* MovieObserver = nullptr; // Owned by the active Hybrid renderer.
    explicit GPU(melonDS::NDS& nds, std::unique_ptr<Renderer>&& renderer = nullptr) noexcept;
    ~GPU() noexcept;
    void Reset() noexcept;
    void Stop() noexcept;

    void DoSavestate(Savestate* file) noexcept;

    void SetRenderer(std::unique_ptr<Renderer>&& renderer) noexcept;
    const Renderer& GetRenderer() const noexcept { return *Rend; }
    Renderer& GetRenderer() noexcept { return *Rend; }

    // return value for GetFramebuffers:
    // true -> pointers to RAM framebuffers are returned via the parameters
    // false -> this renderer doesn't use RAM framebuffers
    //          - values are renderer-specific (ie. OpenGL texture handle)
    bool GetFramebuffers(void** top, void** bottom);

    u8* GetUniqueBankPtr(u32 mask, u32 offset) noexcept;
    const u8* GetUniqueBankPtr(u32 mask, u32 offset) const noexcept;

    u8 Read8(u32 addr);
    u16 Read16(u32 addr);
    u32 Read32(u32 addr);
    void Write8(u32 addr, u8 val);
    void Write16(u32 addr, u16 val);
    void Write32(u32 addr, u32 val);

    void MapVRAM_AB(u32 bank, u8 cnt) noexcept;
    void MapVRAM_CD(u32 bank, u8 cnt) noexcept;
    void MapVRAM_E(u32 bank, u8 cnt) noexcept;
    void MapVRAM_FG(u32 bank, u8 cnt) noexcept;
    void MapVRAM_H(u32 bank, u8 cnt) noexcept;
    void MapVRAM_I(u32 bank, u8 cnt) noexcept;

    /*
        VRAM syncing code for display capture blocks

        The software renderer will write display captures straight to VRAM, making this unnecessary.
        However, hardware-accelerated renderers may want to keep display captures in GPU memory unless
        it is necessary to read them back. This syncing system assists with that.

        Those checks are limited to banks A..D, since those are the only ones that can be used for
        display capture.

        TODO: make checks more efficient
    */

    void SyncVRAM_LCDC(u32 addr, bool write, u32 bytes = 0)
    {
        u32 bank = (addr >> 17) & 0x7;
        if (bank >= 4) return;

        if (VRAMMap_LCDC & (1<<bank))
            SyncVRAMCaptureBlock((addr >> 15) & 0xF, write, addr & 0x1FFFF, bytes);
    }

    void SyncVRAM_ABG(u32 addr, bool write)
    {
        u32 mask = VRAMMap_ABG[(addr >> 14) & 0x1F];
        addr = (addr >> 15) & 0x3;
        if (mask & (1<<0)) SyncVRAMCaptureBlock((0<<2) | addr, write);
        if (mask & (1<<1)) SyncVRAMCaptureBlock((1<<2) | addr, write);
        if (mask & (1<<2)) SyncVRAMCaptureBlock((2<<2) | addr, write);
        if (mask & (1<<3)) SyncVRAMCaptureBlock((3<<2) | addr, write);
    }

    void SyncVRAM_AOBJ(u32 addr, bool write)
    {
        u32 mask = VRAMMap_AOBJ[(addr >> 14) & 0xF];
        addr = (addr >> 15) & 0x3;
        if (mask & (1<<0)) SyncVRAMCaptureBlock((0<<2) | addr, write);
        if (mask & (1<<1)) SyncVRAMCaptureBlock((1<<2) | addr, write);
    }

    void SyncVRAM_BBG(u32 addr, bool write)
    {
        u32 mask = VRAMMap_BBG[(addr >> 14) & 0x7];
        addr = (addr >> 15) & 0x3;
        if (mask & (1<<2)) SyncVRAMCaptureBlock((2<<2) | addr, write);
    }

    void SyncVRAM_BOBJ(u32 addr, bool write)
    {
        u32 mask = VRAMMap_BOBJ[(addr >> 14) & 0x7];
        addr = (addr >> 15) & 0x3;
        if (mask & (1<<3)) SyncVRAMCaptureBlock((3<<2) | addr, write);
    }

    int GetCaptureBlock_LCDC(u32 offset);
    std::optional<DisplayCaptureLayout> GetVRAMDisplayCapture(const VRAMDisplayRow& row) const;
    std::optional<DisplayCaptureLayout> GetCompletedCaptureLayout(u32 bank,u32 block) const;
    struct CaptureCopy
    {
        u32 Bank;
        u32 RAMOffset;
        const u8* Data;
    };
    std::optional<CaptureCopy> ObserveCaptureCopy(CaptureCopyTracker& tracker, u32 source,
                                                  u32 destination, u32 bytes) const;
    bool HasUnsyncedVRAMCaptureBlock(u32 block) const;
    void SyncVRAMCaptureBlockForRead(u32 block);
    void NotifyVRAMWrite(u32 bank, u32 offset, u32 bytes, bool changed) noexcept;

    // The caller has selected a mapped small bank. Keep write notifications
    // consistent across BG, OBJ and LCDC aliases, including identical writes.
    template<typename T>
    void WriteVRAM_SmallBank(u32 bank, u32 addr, T val)
    {
        const u32 offset = addr & VRAMMask[bank];
        T& dst = *(T*)&VRAM[bank][offset];
        const bool changed = dst != val;
        dst = val;
        VRAMDirty[bank][offset / VRAMDirtyGranularity] = true;
        NotifyVRAMWrite(bank, offset, sizeof(T), changed);
    }

    void GetCaptureInfo_ABG(int* info);
    void GetCaptureInfo_AOBJ(int* info);
    void GetCaptureInfo_BBG(int* info);
    void GetCaptureInfo_BOBJ(int* info);
    void GetCaptureInfo_Texture(int* info);

    template<typename T>
    T ReadVRAM_LCDC(u32 addr) const noexcept
    {
        int bank;

        switch (addr & 0xFF8FC000)
        {
        case 0x06800000: case 0x06804000: case 0x06808000: case 0x0680C000:
        case 0x06810000: case 0x06814000: case 0x06818000: case 0x0681C000:
            bank = 0;
            addr &= 0x1FFFF;
            break;

        case 0x06820000: case 0x06824000: case 0x06828000: case 0x0682C000:
        case 0x06830000: case 0x06834000: case 0x06838000: case 0x0683C000:
            bank = 1;
            addr &= 0x1FFFF;
            break;

        case 0x06840000: case 0x06844000: case 0x06848000: case 0x0684C000:
        case 0x06850000: case 0x06854000: case 0x06858000: case 0x0685C000:
            bank = 2;
            addr &= 0x1FFFF;
            break;

        case 0x06860000: case 0x06864000: case 0x06868000: case 0x0686C000:
        case 0x06870000: case 0x06874000: case 0x06878000: case 0x0687C000:
            bank = 3;
            addr &= 0x1FFFF;
            break;

        case 0x06880000: case 0x06884000: case 0x06888000: case 0x0688C000:
            bank = 4;
            addr &= 0xFFFF;
            break;

        case 0x06890000:
            bank = 5;
            addr &= 0x3FFF;
            break;

        case 0x06894000:
            bank = 6;
            addr &= 0x3FFF;
            break;

        case 0x06898000:
        case 0x0689C000:
            bank = 7;
            addr &= 0x7FFF;
            break;

        case 0x068A0000:
            bank = 8;
            addr &= 0x3FFF;
            break;

        default: return 0;
        }

        if (VRAMMap_LCDC & (1<<bank)) return *(T*)&VRAM[bank][addr];

        return 0;
    }

    template<typename T>
    void WriteVRAM_LCDC(u32 addr, T val)
    {
        int bank;

        switch (addr & 0xFF8FC000)
        {
        case 0x06800000: case 0x06804000: case 0x06808000: case 0x0680C000:
        case 0x06810000: case 0x06814000: case 0x06818000: case 0x0681C000:
            bank = 0;
            addr &= 0x1FFFF;
            break;

        case 0x06820000: case 0x06824000: case 0x06828000: case 0x0682C000:
        case 0x06830000: case 0x06834000: case 0x06838000: case 0x0683C000:
            bank = 1;
            addr &= 0x1FFFF;
            break;

        case 0x06840000: case 0x06844000: case 0x06848000: case 0x0684C000:
        case 0x06850000: case 0x06854000: case 0x06858000: case 0x0685C000:
            bank = 2;
            addr &= 0x1FFFF;
            break;

        case 0x06860000: case 0x06864000: case 0x06868000: case 0x0686C000:
        case 0x06870000: case 0x06874000: case 0x06878000: case 0x0687C000:
            bank = 3;
            addr &= 0x1FFFF;
            break;

        case 0x06880000: case 0x06884000: case 0x06888000: case 0x0688C000:
            bank = 4;
            addr &= 0xFFFF;
            break;

        case 0x06890000:
            bank = 5;
            addr &= 0x3FFF;
            break;

        case 0x06894000:
            bank = 6;
            addr &= 0x3FFF;
            break;

        case 0x06898000:
        case 0x0689C000:
            bank = 7;
            addr &= 0x7FFF;
            break;

        case 0x068A0000:
            bank = 8;
            addr &= 0x3FFF;
            break;

        default: return;
        }

        if (VRAMMap_LCDC & (1<<bank))
        {
            T& dst = *(T*)&VRAM[bank][addr];
            const bool changed = dst != val;
            dst = val;
            VRAMDirty[bank][addr / VRAMDirtyGranularity] = true;
            NotifyVRAMWrite(bank, addr, sizeof(T), changed);
        }
    }


    template<typename T>
    T ReadVRAM_ABG(u32 addr) const noexcept
    {
        u8* ptr = VRAMPtr_ABG[(addr >> 14) & 0x1F];
        if (ptr) return *(T*)&ptr[addr & 0x3FFF];

        T ret = 0;
        u32 mask = VRAMMap_ABG[(addr >> 14) & 0x1F];

        if (mask & (1<<0)) ret |= *(T*)&VRAM_A[addr & 0x1FFFF];
        if (mask & (1<<1)) ret |= *(T*)&VRAM_B[addr & 0x1FFFF];
        if (mask & (1<<2)) ret |= *(T*)&VRAM_C[addr & 0x1FFFF];
        if (mask & (1<<3)) ret |= *(T*)&VRAM_D[addr & 0x1FFFF];
        if (mask & (1<<4)) ret |= *(T*)&VRAM_E[addr & 0xFFFF];
        if (mask & (1<<5)) ret |= *(T*)&VRAM_F[addr & 0x3FFF];
        if (mask & (1<<6)) ret |= *(T*)&VRAM_G[addr & 0x3FFF];

        return ret;
    }

    template<typename T>
    void WriteVRAM_ABG(u32 addr, T val)
    {
        u32 mask = VRAMMap_ABG[(addr >> 14) & 0x1F];

        if (mask & (1<<0))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_A[offset];
            const bool changed = dst != val;
            VRAMDirty[0][offset / VRAMDirtyGranularity] = true;
            dst = val;
            NotifyVRAMWrite(0, offset, sizeof(T), changed);
        }
        if (mask & (1<<1))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_B[offset];
            const bool changed = dst != val;
            VRAMDirty[1][offset / VRAMDirtyGranularity] = true;
            dst = val;
            NotifyVRAMWrite(1, offset, sizeof(T), changed);
        }
        if (mask & (1<<2))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_C[offset];
            const bool changed = dst != val;
            VRAMDirty[2][offset / VRAMDirtyGranularity] = true;
            dst = val;
            NotifyVRAMWrite(2, offset, sizeof(T), changed);
        }
        if (mask & (1<<3))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_D[offset];
            const bool changed = dst != val;
            VRAMDirty[3][offset / VRAMDirtyGranularity] = true;
            dst = val;
            NotifyVRAMWrite(3, offset, sizeof(T), changed);
        }
        if (mask & (1<<4))
        {
            WriteVRAM_SmallBank<T>(4, addr, val);
        }
        if (mask & (1<<5))
        {
            WriteVRAM_SmallBank<T>(5, addr, val);
        }
        if (mask & (1<<6))
        {
            WriteVRAM_SmallBank<T>(6, addr, val);
        }
    }


    template<typename T>
    T ReadVRAM_AOBJ(u32 addr) const noexcept
    {
        u8* ptr = VRAMPtr_AOBJ[(addr >> 14) & 0xF];
        if (ptr) return *(T*)&ptr[addr & 0x3FFF];

        T ret = 0;
        u32 mask = VRAMMap_AOBJ[(addr >> 14) & 0xF];

        if (mask & (1<<0)) ret |= *(T*)&VRAM_A[addr & 0x1FFFF];
        if (mask & (1<<1)) ret |= *(T*)&VRAM_B[addr & 0x1FFFF];
        if (mask & (1<<4)) ret |= *(T*)&VRAM_E[addr & 0xFFFF];
        if (mask & (1<<5)) ret |= *(T*)&VRAM_F[addr & 0x3FFF];
        if (mask & (1<<6)) ret |= *(T*)&VRAM_G[addr & 0x3FFF];

        return ret;
    }

    template<typename T>
    void WriteVRAM_AOBJ(u32 addr, T val)
    {
        u32 mask = VRAMMap_AOBJ[(addr >> 14) & 0xF];

        if (mask & (1<<0))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_A[offset];
            const bool changed = dst != val;
            VRAMDirty[0][offset / VRAMDirtyGranularity] = true;
            dst = val;
            NotifyVRAMWrite(0, offset, sizeof(T), changed);
        }
        if (mask & (1<<1))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_B[offset];
            const bool changed = dst != val;
            VRAMDirty[1][offset / VRAMDirtyGranularity] = true;
            dst = val;
            NotifyVRAMWrite(1, offset, sizeof(T), changed);
        }
        if (mask & (1<<4))
        {
            WriteVRAM_SmallBank<T>(4, addr, val);
        }
        if (mask & (1<<5))
        {
            WriteVRAM_SmallBank<T>(5, addr, val);
        }
        if (mask & (1<<6))
        {
            WriteVRAM_SmallBank<T>(6, addr, val);
        }
    }


    template<typename T>
    T ReadVRAM_BBG(u32 addr) const noexcept
    {
        u8* ptr = VRAMPtr_BBG[(addr >> 14) & 0x7];
        if (ptr) return *(T*)&ptr[addr & 0x3FFF];

        T ret = 0;
        u32 mask = VRAMMap_BBG[(addr >> 14) & 0x7];

        if (mask & (1<<2)) ret |= *(T*)&VRAM_C[addr & 0x1FFFF];
        if (mask & (1<<7)) ret |= *(T*)&VRAM_H[addr & 0x7FFF];
        if (mask & (1<<8)) ret |= *(T*)&VRAM_I[addr & 0x3FFF];

        return ret;
    }

    template<typename T>
    void WriteVRAM_BBG(u32 addr, T val)
    {
        u32 mask = VRAMMap_BBG[(addr >> 14) & 0x7];

        if (mask & (1<<2))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_C[offset];
            const bool changed = dst != val;
            VRAMDirty[2][offset / VRAMDirtyGranularity] = true;
            dst = val;
            NotifyVRAMWrite(2, offset, sizeof(T), changed);
        }
        if (mask & (1<<7))
        {
            WriteVRAM_SmallBank<T>(7, addr, val);
        }
        if (mask & (1<<8))
        {
            WriteVRAM_SmallBank<T>(8, addr, val);
        }
    }


    template<typename T>
    T ReadVRAM_BOBJ(u32 addr) const noexcept
    {
        u8* ptr = VRAMPtr_BOBJ[(addr >> 14) & 0x7];
        if (ptr) return *(T*)&ptr[addr & 0x3FFF];

        T ret = 0;
        u32 mask = VRAMMap_BOBJ[(addr >> 14) & 0x7];

        if (mask & (1<<3)) ret |= *(T*)&VRAM_D[addr & 0x1FFFF];
        if (mask & (1<<8)) ret |= *(T*)&VRAM_I[addr & 0x3FFF];

        return ret;
    }

    template<typename T>
    void WriteVRAM_BOBJ(u32 addr, T val)
    {
        u32 mask = VRAMMap_BOBJ[(addr >> 14) & 0x7];

        if (mask & (1<<3))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_D[offset];
            const bool changed = dst != val;
            VRAMDirty[3][offset / VRAMDirtyGranularity] = true;
            dst = val;
            NotifyVRAMWrite(3, offset, sizeof(T), changed);
        }
        if (mask & (1<<8))
        {
            WriteVRAM_SmallBank<T>(8, addr, val);
        }
    }

    template<typename T>
    T ReadVRAM_ARM7(u32 addr) const noexcept
    {
        T ret = 0;
        u32 mask = VRAMMap_ARM7[(addr >> 17) & 0x1];

        if (mask & (1<<2)) ret |= *(T*)&VRAM_C[addr & 0x1FFFF];
        if (mask & (1<<3)) ret |= *(T*)&VRAM_D[addr & 0x1FFFF];

        return ret;
    }

    template<typename T>
    void WriteVRAM_ARM7(u32 addr, T val)
    {
        u32 mask = VRAMMap_ARM7[(addr >> 17) & 0x1];

        if (mask & (1<<2))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_C[offset];
            const bool changed = dst != val;
            dst = val;
            NotifyVRAMWrite(2, offset, sizeof(T), changed);
        }
        if (mask & (1<<3))
        {
            const u32 offset = addr & 0x1FFFF;
            T& dst = *(T*)&VRAM_D[offset];
            const bool changed = dst != val;
            dst = val;
            NotifyVRAMWrite(3, offset, sizeof(T), changed);
        }
    }


    template<typename T>
    T ReadVRAM_BG(u32 addr) const noexcept
    {
        if ((addr & 0xFFE00000) == 0x06000000)
            return ReadVRAM_ABG<T>(addr);
        else
            return ReadVRAM_BBG<T>(addr);
    }

    template<typename T>
    T ReadVRAM_OBJ(u32 addr) const noexcept
    {
        if ((addr & 0xFFE00000) == 0x06400000)
            return ReadVRAM_AOBJ<T>(addr);
        else
            return ReadVRAM_BOBJ<T>(addr);
    }


    template<typename T>
    T ReadVRAM_Texture(u32 addr) const noexcept
    {
        T ret = 0;
        u32 mask = VRAMMap_Texture[(addr >> 17) & 0x3];

        if (mask & (1<<0)) ret |= *(T*)&VRAM_A[addr & 0x1FFFF];
        if (mask & (1<<1)) ret |= *(T*)&VRAM_B[addr & 0x1FFFF];
        if (mask & (1<<2)) ret |= *(T*)&VRAM_C[addr & 0x1FFFF];
        if (mask & (1<<3)) ret |= *(T*)&VRAM_D[addr & 0x1FFFF];

        return ret;
    }

    template<typename T>
    T ReadVRAM_TexPal(u32 addr) const noexcept
    {
        T ret = 0;
        u32 mask = VRAMMap_TexPal[(addr >> 14) & 0x7];

        if (mask & (1<<4)) ret |= *(T*)&VRAM_E[addr & 0xFFFF];
        if (mask & (1<<5)) ret |= *(T*)&VRAM_F[addr & 0x3FFF];
        if (mask & (1<<6)) ret |= *(T*)&VRAM_G[addr & 0x3FFF];

        return ret;
    }

    template<typename T>
    T ReadPalette(u32 addr) const noexcept
    {
        return *(T*)&Palette[addr & 0x7FF];
    }

    template<typename T>
    void WritePalette(u32 addr, T val)
    {
        addr &= 0x7FF;

        *(T*)&Palette[addr] = val;
        // A word at BG palette offset zero also writes visible entry 1.
        // Only a backdrop-only write can skip the palette texture upload.
        const bool backdrop = (addr & 0x3FE) == 0;
        const u32 dirty = backdrop ? (sizeof(T) == 4 ? 0x11u : 0x10u) : 1u;
        PaletteDirty |= dirty << (addr / VRAMDirtyGranularity);
    }

    template<typename T>
    T ReadOAM(u32 addr) const noexcept
    {
        return *(T*)&OAM[addr & 0x7FF];
    }

    template<typename T>
    void WriteOAM(u32 addr, T val)
    {
        addr &= 0x7FF;

        *(T*)&OAM[addr] = val;
        OAMDirty |= 1 << (addr / 1024);
    }

    template <typename T>
    inline T ReadVRAMFlat_Texture(u32 addr) const
    {
        return *(T*)&VRAMFlat_Texture[addr & 0x7FFFF];
    }
    template <typename T>
    inline T ReadVRAMFlat_TexPal(u32 addr) const
    {
        return *(T*)&VRAMFlat_TexPal[addr & 0x1FFFF];
    }

    void SetPowerCnt(u32 val) noexcept;

    void StartFrame() noexcept;
    void FinishFrame(u32 lines) noexcept;
    void BlankFrame() noexcept;
    void StartScanline(u32 line) noexcept;
    void StartHBlank(u32 line) noexcept;

    void Restart3DFrame() noexcept;

    void DisplayFIFO(u32 x) noexcept;

    void SetDispStat(u32 cpu, u16 val, u16 mask) noexcept;
    void SetVCount(u16 val, u16 mask) noexcept;

    bool MakeVRAMFlat_ABGCoherent(NonStupidBitField<512*1024/VRAMDirtyGranularity>& dirty) noexcept;
    bool MakeVRAMFlat_BBGCoherent(NonStupidBitField<128*1024/VRAMDirtyGranularity>& dirty) noexcept;

    bool MakeVRAMFlat_AOBJCoherent(NonStupidBitField<256*1024/VRAMDirtyGranularity>& dirty) noexcept;
    bool MakeVRAMFlat_BOBJCoherent(NonStupidBitField<128*1024/VRAMDirtyGranularity>& dirty) noexcept;

    bool MakeVRAMFlat_ABGExtPalCoherent(NonStupidBitField<32*1024/VRAMDirtyGranularity>& dirty) noexcept;
    bool MakeVRAMFlat_BBGExtPalCoherent(NonStupidBitField<32*1024/VRAMDirtyGranularity>& dirty) noexcept;

    bool MakeVRAMFlat_AOBJExtPalCoherent(NonStupidBitField<8*1024/VRAMDirtyGranularity>& dirty) noexcept;
    bool MakeVRAMFlat_BOBJExtPalCoherent(NonStupidBitField<8*1024/VRAMDirtyGranularity>& dirty) noexcept;

    bool MakeVRAMFlat_TextureCoherent(NonStupidBitField<512*1024/VRAMDirtyGranularity>& dirty) noexcept;
    bool MakeVRAMFlat_TexPalCoherent(NonStupidBitField<128*1024/VRAMDirtyGranularity>& dirty) noexcept;

    melonDS::NDS& NDS;

    bool ScreensEnabled = false;
    bool ScreenSwap = false;

    u16 VCount = 0;
    u16 TotalScanlines = 0;
    u16 DispStat[2] {};
    u8 VRAMCNT[9] {};
    // Derived source dependency, shared by renderers; never guest/save data.
    // Every effective mapping change (including a change restored in one row)
    // advances this generation. Reset/load cache reconstruction advances it too.
    u64 VRAMMappingGeneration = 0;
    u64 FlatAOBJRevision = 0;
    u64 FlatBOBJRevision = 0, FlatAOBJExtPalRevision = 0;
    u64 FlatABGRevision = 0;
    // Visible bytes feeding Engine A display-only rows (BG VRAM and extended palettes).
    u64 EngineAOperandRevision = 0;
    u64 FlatBBGRevision = 0;
    u64 FlatBGExtPalRevision[2] {};
    u64 FlatBOBJExtPalRevision = 0;
    u8 VRAMSTAT = 0;

    u16 MasterBrightnessA;
    u16 MasterBrightnessB;

    u16 DispFIFO[16];
    u8 DispFIFOReadPtr;
    u8 DispFIFOWritePtr;
    alignas(8) u16 DispFIFOBuffer[256];

    u32 CaptureCnt;
    bool CaptureEnable;

    alignas(u64) u8 Palette[2*1024] {};
    alignas(u64) u8 OAM[2*1024] {};

    alignas(u64) u8 VRAM_A[128*1024] {};
    alignas(u64) u8 VRAM_B[128*1024] {};
    alignas(u64) u8 VRAM_C[128*1024] {};
    alignas(u64) u8 VRAM_D[128*1024] {};
    alignas(u64) u8 VRAM_E[ 64*1024] {};
    alignas(u64) u8 VRAM_F[ 16*1024] {};
    alignas(u64) u8 VRAM_G[ 16*1024] {};
    alignas(u64) u8 VRAM_H[ 32*1024] {};
    alignas(u64) u8 VRAM_I[ 16*1024] {};

    u8* const VRAM[9]     = {VRAM_A,  VRAM_B,  VRAM_C,  VRAM_D,  VRAM_E, VRAM_F, VRAM_G, VRAM_H, VRAM_I};
    u32 const VRAMMask[9] = {0x1FFFF, 0x1FFFF, 0x1FFFF, 0x1FFFF, 0xFFFF, 0x3FFF, 0x3FFF, 0x7FFF, 0x3FFF};

    u32 VRAMMap_LCDC = 0;
    u32 VRAMMap_ABG[0x20] {};
    u32 VRAMMap_AOBJ[0x10] {};
    u32 VRAMMap_BBG[0x8] {};
    u32 VRAMMap_BOBJ[0x8] {};
    u32 VRAMMap_ABGExtPal[4] {};
    u32 VRAMMap_AOBJExtPal {};
    u32 VRAMMap_BBGExtPal[4] {};
    u32 VRAMMap_BOBJExtPal {};
    u32 VRAMMap_Texture[4] {};
    u32 VRAMMap_TexPal[8] {};
    u32 VRAMMap_ARM7[2] {};

    u8* VRAMPtr_ABG[0x20] {};
    u8* VRAMPtr_AOBJ[0x10] {};
    u8* VRAMPtr_BBG[0x8] {};
    u8* VRAMPtr_BOBJ[0x8] {};

    melonDS::GPU2D GPU2D_A;
    melonDS::GPU2D GPU2D_B;
    melonDS::GPU3D GPU3D;

    NonStupidBitField<128*1024/VRAMDirtyGranularity> VRAMDirty[9] {};
    VRAMTrackingSet<512*1024, 16*1024> VRAMDirty_ABG {};
    VRAMTrackingSet<256*1024, 16*1024> VRAMDirty_AOBJ {};
    VRAMTrackingSet<128*1024, 16*1024> VRAMDirty_BBG {};
    VRAMTrackingSet<128*1024, 16*1024> VRAMDirty_BOBJ {};

    VRAMTrackingSet<32*1024, 8*1024> VRAMDirty_ABGExtPal {};
    VRAMTrackingSet<32*1024, 8*1024> VRAMDirty_BBGExtPal {};
    VRAMTrackingSet<8*1024, 8*1024> VRAMDirty_AOBJExtPal {};
    VRAMTrackingSet<8*1024, 8*1024> VRAMDirty_BOBJExtPal {};

    VRAMTrackingSet<512*1024, 128*1024> VRAMDirty_Texture {};
    VRAMTrackingSet<128*1024, 16*1024> VRAMDirty_TexPal {};

    u8 VRAMFlat_ABG[512*1024] {};
    u8 VRAMFlat_BBG[128*1024] {};
    u8 VRAMFlat_AOBJ[256*1024] {};
    u8 VRAMFlat_BOBJ[128*1024] {};

    alignas(u16) u8 VRAMFlat_ABGExtPal[32*1024] {};
    alignas(u16) u8 VRAMFlat_BBGExtPal[32*1024] {};

    alignas(u16) u8 VRAMFlat_AOBJExtPal[8*1024] {};
    alignas(u16) u8 VRAMFlat_BOBJExtPal[8*1024] {};

    alignas(u64) u8 VRAMFlat_Texture[512*1024] {};
    alignas(u64) u8 VRAMFlat_TexPal[128*1024] {};

    u32 OAMDirty = 0;
    u32 PaletteDirty = 0;

private:
    friend class LCDRouteShadow;
    VRAMDisplayAuthority* VRAMWriteObserver = nullptr;

    void ResetVRAMCache() noexcept;

    template<typename T>
    T ReadVRAM_ABGExtPal(u32 addr) const noexcept
    {
        u32 mask = VRAMMap_ABGExtPal[(addr >> 13) & 0x3];

        T ret = 0;
        if (mask & (1<<4)) ret |= *(T*)&VRAM_E[addr & 0x7FFF];
        if (mask & (1<<5)) ret |= *(T*)&VRAM_F[addr & 0x3FFF];
        if (mask & (1<<6)) ret |= *(T*)&VRAM_G[addr & 0x3FFF];

        return ret;
    }

    template<typename T>
    T ReadVRAM_BBGExtPal(u32 addr) const noexcept
    {
        u32 mask = VRAMMap_BBGExtPal[(addr >> 13) & 0x3];

        T ret = 0;
        if (mask & (1<<7)) ret |= *(T*)&VRAM_H[addr & 0x7FFF];

        return ret;
    }

    template<typename T>
    T ReadVRAM_AOBJExtPal(u32 addr) const noexcept
    {
        u32 mask = VRAMMap_AOBJExtPal;

        T ret = 0;
        if (mask & (1<<4)) ret |= *(T*)&VRAM_F[addr & 0x1FFF];
        if (mask & (1<<5)) ret |= *(T*)&VRAM_G[addr & 0x1FFF];

        return ret;
    }

    template<typename T>
    T ReadVRAM_BOBJExtPal(u32 addr) const noexcept
    {
        u32 mask = VRAMMap_BOBJExtPal;

        T ret = 0;
        if (mask & (1<<8)) ret |= *(T*)&VRAM_I[addr & 0x1FFF];

        return ret;
    }

    template <u32 MappingGranularity, u32 Size>
    constexpr bool CopyLinearVRAM(u8* flat, const u32* mappings, NonStupidBitField<Size>& dirty,
                                  u64 (GPU::* const slowAccess)(u32) const noexcept, u64* contentRevision = nullptr) noexcept
    {
        const u32 VRAMBitsPerMapping = MappingGranularity / VRAMDirtyGranularity;

        bool change = false;
        bool bytesChanged = false;

        typename NonStupidBitField<Size>::Iterator it = dirty.Begin();
        while (it != dirty.End())
        {
            u32 offset = *it * VRAMDirtyGranularity;
            u8* dst = flat + offset;
            u8* fastAccess = GetUniqueBankPtr(mappings[*it / VRAMBitsPerMapping], offset);
            if (fastAccess)
            {
                if (contentRevision && !bytesChanged)
                    bytesChanged = std::memcmp(dst, fastAccess, VRAMDirtyGranularity) != 0;
                memcpy(dst, fastAccess, VRAMDirtyGranularity);
            }
            else
            {
                for (u32 i = 0; i < VRAMDirtyGranularity; i += 8)
                {
                    const u64 value = (this->*slowAccess)(offset + i);
                    if (contentRevision && value != *(u64*)&dst[i]) bytesChanged = true;
                    *(u64*)&dst[i] = value;
                }
            }
            change = true;
            it++;
        }
        // A dirty block can be rewritten with identical bytes. Other callers
        // still need the original dirty indication for their own observations.
        if (bytesChanged) ++*contentRevision;
        return change;
    }

    u16* GetUniqueBankCBF(u32 mask, u32 offset);
    void VRAMCBFlagsSet(u32 bank, u32 block, u16 val);
    void VRAMCBFlagsClear(u32 bank, u32 block);
    void VRAMCBFlagsOr(u32 bank, u32 block, u16 val);
    void CheckCaptureStart();
    void CheckCaptureEnd();
    void SyncVRAMCaptureBlock(u32 block, bool write, u32 offset = 0, u32 bytes = 0);
    void SyncAllVRAMCaptures(bool invalidate);
    void GetCaptureInfo(int* info, u16** cbf, int len);

    void SetDispStatIRQ(int cpu, int num);

    bool UsesDisplayFIFO();
    void SampleDisplayFIFO(u32 offset, u32 num);

    bool VCountOverride = false;
    u16 NextVCount = 0;

    bool RunFIFO = false;

    u16 VMatch[2] {};

    std::unique_ptr<Renderer> Rend = nullptr;

    u16 VRAMCaptureBlockFlags[16] {};

    u16* VRAMCBF_ABG[0x20] {};
    u16* VRAMCBF_AOBJ[0x10] {};
    u16* VRAMCBF_BBG[0x8] {};
    u16* VRAMCBF_BOBJ[0x8] {};
};


enum class SavestateBoundary { Save, Load, FailedLoad };

class Renderer
{
public:
    explicit Renderer(melonDS::GPU& gpu) : GPU(gpu), BackBuffer(0) {}
    virtual ~Renderer() {}
    virtual bool Init() = 0;
    virtual void Reset() = 0;
    virtual void Stop() = 0;

    // Optional presentation history for a verified same-session checkpoint.
    virtual bool RetainCheckpointCapture() { return false; }
    virtual void RestoreCheckpointCapture() {}
    virtual void PreSavestate() {}
    virtual void PostSavestate(SavestateBoundary boundary) {}

    virtual void SetRenderSettings(RendererSettings& settings) = 0;

    virtual void DrawScanline(u32 line) = 0;
    virtual void DrawSprites(u32 line) = 0;

    virtual void Start3DRendering() { Rend3D->RenderFrame(); }
    virtual void Finish3DRendering() { Rend3D->FinishRendering(); }
    virtual void Restart3DRendering() { Rend3D->RestartFrame(); }

    virtual void VBlank() = 0;
    virtual void VBlankEnd() = 0;

    virtual void AllocCapture(u32 bank, u32 start, u32 len) = 0;
    // A partial access can retire the core's capture flags while scanout
    // continues writing. Check these later writes even on an untracked block.
    void PublishPendingCaptureBlock(u32 block, u32 offset, u32 writeBytes)
    {
        if (PendingCaptureBlocks & (1u << block))
            PublishCaptureBank(block >> 2, offset, writeBytes);
    }

    void PublishPendingCaptures(u32 blocks = 0xFFFFu)
    {
        const u32 pending = PendingCaptureBlocks & blocks;
        if (!pending) return;
        for (u32 bank = 0; bank < 4; ++bank)
            if (pending & (0xFu << (bank * 4)))
                PublishCaptureBank(bank);
    }

    virtual void NotifyVRAMWrite(u32 bank, u32 offset, u32 bytes, bool changed) {}
    virtual void NotifyCaptureBankMapping(u32 bank, u8 cnt) {}
    virtual void NotifyDMA9Copy(u32 source, u32 destination, u32 bytes) {}
    virtual void SyncVRAMCapture(u32 bank, u32 start, u32 len, bool complete, bool invalidate,
                                 CaptureSync reason = CaptureSync::Read) = 0;

    // a renderer may render to RAM buffers, or to something else (ie. OpenGL)
    // if the renderer uses RAM buffers, they should be 32-bit BGRA, 256x192 for each screen
    virtual bool GetFramebuffers(void** top, void** bottom) = 0;
    // CPU presentation can have a different size from the native capture frame.
    virtual bool GetPresentationFramebuffers(void** top, void** bottom, int& width, int& height)
    {
        width = 256;
        height = 192;
        return GetFramebuffers(top, bottom);
    }
    virtual bool ReadWholeScene2DDebugView(int screen,
                                           WholeScene2DDebugView view,
                                           int& width,
                                           int& height,
                                           std::vector<u32>& rgba,
                                           std::string* status = nullptr,
                                           WholeScene2DDebugReadContext* context = nullptr)
    {
        width = 0;
        height = 0;
        rgba.clear();
        if (status)
            *status = "Whole-scene 2D debug views are unavailable for this renderer.";
        return false;
    }
    virtual bool SetWholeScene2DDebugPoison(bool source3D,
                                            bool native3DResolve,
                                            bool native3DResolveAlpha,
                                            std::string* status = nullptr)
    {
        if (status)
            *status = "Whole-scene 2D debug poison controls are unavailable for this renderer.";
        return false;
    }
    virtual bool SetWholeScene2DDebugViewsActive(bool active,
                                                 std::string* status = nullptr)
    {
        if (status)
            *status = "Whole-scene 2D debug view controls are unavailable for this renderer.";
        return false;
    }
    // Content probes are explicit diagnostics; timing collection must not arm them.
    virtual bool SetCaptureLumaProbeEnabled(bool enabled) { return !enabled; }
    virtual bool IsCaptureLumaProbeEnabled() const { return false; }
    virtual u64 GetCaptureLumaProbeReadbackCount() const { return 0; }
    virtual bool ReadWholeScene2DTimingCSV(std::string& header, std::string& row)
    {
        header.clear();
        row.clear();
        return false;
    }
    virtual void SetWholeScene2DTimingFrame(u64 frame, bool valid)
    {
        (void)frame;
        (void)valid;
    }
    virtual bool SetWholeScene2DRollingDebugCapture(bool enabled,
                                                    int frameCount,
                                                    std::string* status = nullptr)
    {
        if (status)
            *status = "Whole-scene 2D rolling debug capture is unavailable for this renderer.";
        return false;
    }
    virtual bool ReadWholeScene2DCurrentFinalDebugFrame(WholeScene2DFinalDebugFrame& frame,
                                                        std::string* status = nullptr)
    {
        frame = {};
        if (status)
            *status = "Whole-scene 2D final-frame debug capture is unavailable for this renderer.";
        return false;
    }
    virtual bool ReadWholeScene2DRollingDebugFrames(std::vector<WholeScene2DFinalDebugFrame>& frames,
                                                    std::string* status = nullptr)
    {
        frames.clear();
        if (status)
            *status = "Whole-scene 2D rolling debug capture is unavailable for this renderer.";
        return false;
    }
    virtual bool ReadTextureScalingDebugStats(TextureScalingDebugStats& stats,
                                              std::string* status = nullptr)
    {
        stats = {};
        if (status)
            *status = "3D texture scaling debug stats are unavailable for this renderer.";
        return false;
    }
    virtual bool ResetTextureScalingDebugStats(std::string* status = nullptr)
    {
        if (status)
            *status = "3D texture scaling debug stats are unavailable for this renderer.";
        return false;
    }
    virtual bool ReadTextureScalingDebugLastMiss(TextureScalingDebugLastMiss& miss,
                                                 std::string* status = nullptr)
    {
        miss = {};
        if (status)
            *status = "3D texture scaling last-miss data are unavailable for this renderer.";
        return false;
    }
    virtual bool SetTextureScalingDebugCaptureEnabled(bool enabled,
                                                      std::string* status = nullptr)
    {
        if (status)
            *status = "3D texture scaling miss capture is unavailable for this renderer.";
        return false;
    }
    virtual bool ReadTextureScalingDebugFrameTextures(TextureScalingDebugFrameTextures& frame,
                                                      std::string* status = nullptr)
    {
        frame = {};
        if (status)
            *status = "3D texture frame browsing is unavailable for this renderer.";
        return false;
    }
    virtual bool SetTextureScalingDebugFrameCaptureEnabled(bool enabled,
                                                           std::string* status = nullptr)
    {
        if (status)
            *status = "3D texture frame capture is unavailable for this renderer.";
        return false;
    }
    virtual void SwapBuffers() { BackBuffer ^= 1; }

    virtual bool NeedsShaderCompile() { return false; }
    virtual void ShaderCompileStep(int& current, int& count) {}

protected:
    melonDS::GPU& GPU;

    int BackBuffer;

    // Four 32 KiB blocks per bank, A-D. Only the owning renderer sets bits.
    u16 PendingCaptureBlocks = 0;
    virtual void PublishCaptureBank(u32 bank, u32 offset = 0, u32 writeBytes = 0) {}

    std::unique_ptr<Renderer2D> Rend2D_A;
    std::unique_ptr<Renderer2D> Rend2D_B;
    std::unique_ptr<Renderer3D> Rend3D;
};

}

#endif
