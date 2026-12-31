# GBA469

GBA469 is a C11 Game Boy Advance emulator for small homebrew cartridges. The
desktop app uses SDL2 for keyboard input, nearest-neighbor integer scaling, and
frame pacing at about 59.74 frames per second.

## Build and run

Install a C11 compiler, Make, pkg-config, SDL2 development headers, and Python 3.
Python builds the demo cartridge using the standard library.

```sh
make
make demo-rom
./gba469 demo.gba
./gba469 --headless --frames 10 demo.gba
make test
```

Use `./gba469 ROM.gba` to open another cartridge. The core accepts files from
192 bytes through 32 MiB. Headless mode runs a fixed frame count without
initializing SDL. The desktop also accepts `--frames N` for bounded runs.

## Square Chase

Use the D-pad to move the blue square onto the red target. The square turns
green when it reaches the target. Start resets the board. The generated ROM
contains ARM startup and Thumb gameplay, including VBlank polling and VRAM
drawing. It is designed for direct cartridge boot and omits the BIOS logo data.

| Keyboard | GBA |
| --- | --- |
| Arrow keys | D-pad |
| Z / X | A / B |
| A / S | L / R |
| Enter | Start |
| Backspace | Select |

The desktop clears held buttons on focus loss.

## Core and supported hardware

`gba.h` exposes the SDL-free core. Create a machine, load a ROM from memory or
file, set the ten-bit pressed-button mask, and step one frame at a time.
The framebuffer holds 240×160 opaque ARGB8888 pixels. A failed frame exposes
the fetch address, instruction state, and opcode when available. A data
access fault also gives the data address. Reset retains the cartridge and
reinitializes the machine in ARM System mode at `0x08000000` with its stack
at `0x03007f00`.

- **ARM:** condition codes, NZCV, data processing with immediate and
  register-controlled shifts, byte/halfword/word loads and stores, signed
  byte/halfword loads, B, BL, and BX.
- **Thumb:** immediate and register arithmetic, shifts, logical operations,
  comparisons, high-register ADD/CMP/MOV, literal loads, register/immediate/SP
  offset transfers, PC/SP address arithmetic, conditional and unconditional
  branches, BL, and BX.
- **Bus:** little-endian EWRAM, IWRAM, I/O, palette RAM, VRAM, OAM, and three
  cartridge windows, with RAM mirrors and width-sensitive video memory writes.
  Unmapped data accesses and ROM writes fault. Cartridge reads beyond the
  loaded image also fault.
- **LCD and keypad:** untransformed Mode 3 BG2 bitmap scanlines, forced blank,
  DISPCNT, DISPSTAT, VCOUNT, and active-low KEYINPUT. Timing uses 1232 cycles
  per line and 228 lines per frame, with one provisional cycle per executed
  instruction or skipped conditional instruction.

CPU timing excludes wait states and pipeline costs. Other I/O registers are
passive storage within the mapped I/O range. BIOS, IRQs, exceptions, other
display modes, affine transforms, sprites, DMA, audio, saves, and general
commercial compatibility are future work.

Hardware references are the [ARM7TDMI Technical Reference Manual](https://documentation-service.arm.com/static/5f4786a179ff4c392c0ff819)
and [GBATEK](https://mgba-emu.github.io/gbatek/).
