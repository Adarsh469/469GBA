# GBA469

A Game Boy Advance emulator project written in C. The current program runs
small ARM instruction sequences embedded in the source and checks the results.
It currently starts directly at the cartridge address with registers cleared by
the test harness.

## Build and run

```sh
cc -std=c11 -Wall -Wextra -Wpedantic cpu.c -o gba-demo
./gba-demo
```

The demo reports `R2=7`, shows the four bytes written to RAM as `07 00 00 00`,
and prints `ARM branch test passed`. It also attempts a write to the read-only
cartridge region on purpose, so a `Bus write rejected` message is expected.

## What each file does

| File | Role |
| --- | --- |
| [`cpu.c`](cpu.c) | Holds the CPU state, the memory bus, and the built-in checks. |
| [`README.md`](README.md) | Explains each source file and tracks what we add as the emulator grows. |
| `a.out` | An existing compiled executable. The build command above creates a fresh executable called `gba-demo`. |

### Inside `cpu.c`

- **CPU state.** `ArmCpu` stores 16 register slots and a separate `fetch_pc`,
  the address of the instruction to fetch on the next step. `cpu_init`
  clears the register slots and sets that starting address.
- **Memory bus.** `MemoryBus` connects emulated addresses to C byte arrays.
  Cartridge ROM starts at `0x08000000` and external work RAM (EWRAM) starts at
  `0x02000000`. The bus subtracts the region's base to find the array index.
  The word helpers check bounds and read or write four bytes in little-endian
  order, with the least significant byte first.
- **Instruction execution.** `cpu_step` fetches one 32-bit instruction, checks
  its bit fields to identify the operation, executes it, and updates
  `fetch_pc`. It currently handles unconditional immediate `MOV`, zero-offset
  word `LDR` and `STR`, and `B` without link. A regular step advances by four
  bytes. A branch uses the instruction address plus eight and its encoded
  signed offset. Unsupported instructions stop the demo with a diagnostic.
- **Built-in checks.** `main` runs `MOV R0, #7`, loads the EWRAM address into
  `R1`, stores `R0` at that address, and loads the word back into `R2`.
  `test_branch` checks a forward jump that skips two instructions and a
  backward jump that returns to the same destination.

## Build notes

**Current milestone.** The built-in checks cover ROM address translation, ROM
write rejection, a RAM store/load round trip, and branches in both directions.

**Next milestone.** Add arithmetic and CPU status flags, then use those flags
to run conditional instructions in a small test program. Later milestones
include Thumb instructions, cartridge file loading, and the graphics, input,
and timing needed to run a game. As files are added or split, this guide will
record what each file owns, how it connects to the emulator, and how to check
the new behavior.
