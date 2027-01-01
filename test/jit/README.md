# JIT regressions

Enable `BUILD_JIT_TESTS` in a frontend build with `ENABLE_JIT=ON`. It defaults
to the value of `BUILD_DEBUG_EXPORT_TESTS`, so the existing release CI runs it
on Windows, Linux and both macOS architectures. No ROM, BIOS dump, user
configuration, audio device, or graphics context is needed.

```sh
cmake --build build
ctest --test-dir build -R '^jit-' --output-on-failure
```

Six groups run on all JIT hosts. Windows also tests exception forwarding,
and ARM64 hosts run an additional multiply test.

- `jit-multiply` (ARM64): compare cycles, status flags and register results
  against the interpreter for ARM7 and ARM9. Exercise MUL, MLA, signed and
  unsigned long multiplies with and without accumulation, and Thumb MUL at
  both alignments. Inputs straddle each byte boundary for early termination.
  The ARM cases include flag-setting, flag-preserving and skipped instructions.
- `jit-literals`: ARM9/ARM7 Thumb PC-relative loads at both instruction
  alignments, word/halfword/byte literal changes, folding and branch
  optimizations on/off, requested fastmem on/off, and interpreter controls.
  Every result is checked twice to exercise compilation and cached execution.
  CPU serialization and main RAM also round-trip through `Savestate`, followed
  by a JIT reset. This isolated fixture does not load frontend device state;
  full console savestate loading is covered separately by release game replays.
- `jit-invalidation`: normal memory writes must invalidate overlapping code
  while preserving a disjoint compiled block in the same 512-byte range.
- `jit-irq-return`: enter IRQ mode on ARM9 and ARM7, then return to system
  mode with a six-word conditional LDM. Writeback must advance the IRQ stack
  by 24 bytes and leave the interrupted stack untouched. Compare the first
  execution with two cached executions, including controls with writeback
  off and an unbanked base register (upstream #2622).
- `jit-branches`: changing the maximum block size preserves both combinations
  of mismatched literal and branch settings ([#2654](https://github.com/melonDS-emu/melonDS/pull/2654)).
  The execution tests dirty all general registers before a skipped conditional
  PC write. All fourteen ARM conditions match interpreter registers/flags on
  both emulated CPUs, with branch optimization and requested fastmem on/off.
  Static code-memory slices are reserved in one pass so the normal allocator
  also exercises dynamically allocated code and far calls on x64 hosts.
  On ARM64, compare register branch timing with `JumpTo` across both CPUs,
  instruction alignments, ITCM and cache boundaries. Single-instruction
  blocks also check the cycles and PC for conditional ARM and Thumb code
  ([#2813](https://github.com/melonDS-emu/melonDS/issues/2813)).
- `jit-instances`: two threads run different ARM9 and ARM7 programs at the
  same guest addresses with fast memory requested on and off. Cached loads
  and stores must stay local to each console. After one console exits, the
  survivor resets its JIT and runs new code ([#2135](https://github.com/melonDS-emu/melonDS/issues/2135)).
  Windows also checks that a fifth code allocation is released after use.
- `jit-faults`: a fault at a real generated-code address must be rejected
  before consulting mapping tables when fastmem is off. With fastmem enabled,
  real host reads and writes check ARM9 DTCM, ARM7 RAM, mirrored and smaller
  windows, moving and disabling the mapping, savestate reload and JIT reset.
  The DSi loader test checks that both CPUs keep their 16 MiB RAM views
  until ARM7 signals completion, then use 4 MiB mirrors and correctly
  restore 16 MiB on expansion ([#2789](https://github.com/melonDS-emu/melonDS/issues/2789)).
  Destroying the current console must clear the thread-local pointer, while
  destroying a different console must preserve it (upstream #2804).
  Teardown with active DTCM-split fastmem mappings and compiled blocks must
  unmap without reading `ARM9` DTCM registers and release the host reservation
  ([#2537](https://github.com/melonDS-emu/melonDS/issues/2537)).
  On POSIX hosts, child processes also check forwarding non-access SIGSEGV
  signals to a previous handler and restoring the default signal action.
- `jit-windows-faults` (Windows only) raises a synthetic access violation on
  the emulation thread and a worker without a current console. A downstream
  handler must receive both exceptions under the interpreter and with JIT
  fastmem requested on and off. A second fault during dispatch fails the
  isolated test process immediately (upstream #2804).

The tests verify the effective fastmem setting, including on platforms
where fastmem is unavailable. A Windows x64 run covers the x64 backend
and Windows exception handling. ARM64 and POSIX need separate runs.

Sources include [upstream PR #2747](https://github.com/melonDS-emu/melonDS/pull/2747),
[issue #2782](https://github.com/melonDS-emu/melonDS/issues/2782) with its corrected
macOS fault-handler diagnosis, and [PR #2804](https://github.com/melonDS-emu/melonDS/pull/2804).
The Thumb alignment correction applies to both backends. The synthetic guest
also reproduces the equivalent x64 second-lookup failure.
