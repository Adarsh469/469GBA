# GBA469 architecture

GBA469 is a Game Boy Advance emulator written in C11. Its core runs ARM and
Thumb instructions and models the console’s memory, graphics, audio, input,
and cartridge saves. The SDL2 frontend handles the Linux desktop window,
keyboard, audio playback, and real-time pacing.

The core supports display modes 0–5, timer-driven audio, interrupts, DMA,
and SRAM, Flash, and EEPROM saves. You can boot with a local 16 KiB BIOS
image or boot directly into the cartridge with high-level implementations
of common BIOS calls. Hardware tests still show CPU and peripheral timing
differences. BIOS emulation covers a subset of services, and features such
as link play, RTC, and cartridge sensors are outside the current coverage.
The project has verified homebrew and hardware test ROMs. Commercial game
compatibility and retail BIOS behavior still need local verification. See
the [README](../README.md) for build commands, controls, and test results.

## System architecture

The core keeps the emulated machine in one `Gba` object. It owns the ROM
and BIOS bytes, CPU registers, memory arrays, peripheral state, framebuffer,
and audio sample buffer. The frontend sees that object through the public
API in [gba.h](../gba.h). Core files share its internal layout through
[internal.h](../internal.h) and build without SDL2.

```mermaid
flowchart TD
    Files["Local ROM, optional BIOS, save file"] --> Boot["CLI startup and loaders"]
    Boot --> Core["Gba core API"]
    Keyboard["SDL2 keyboard"] --> Front["Desktop frame loop"]
    Front -->|"Button mask and frame request"| Core
    Headless["Headless frame loop"] -->|"Frame request"| Core
    Core --> Scheduler["Cycle scheduler"]
    Scheduler -->|"Executes instructions"| CPU["ARM7TDMI interpreter"]
    CPU <-->|"Fetch and data accesses"| Bus["Memory bus"]
    Scheduler --> DMA["DMA channels"]
    DMA <-->|"Reads and writes"| Bus
    Bus <--> State["ROM, BIOS, RAM, video memory, I/O, save memory"]
    Scheduler -->|"Advances scanline timing"| LCD["LCD timing and video renderer"]
    Scheduler -->|"Advances timers and mixing"| Audio["PSG and Direct Sound"]
    State --> LCD
    LCD -->|"Framebuffer"| Front
    Audio -->|"Stereo PCM"| Front
    Front --> Output["SDL2 window and audio device"]
```

The arrows show the main runtime paths. There are feedback paths inside the
core. For example, LCD events can request DMA, timer overflows can feed audio
FIFOs, and device events can set interrupt flags that the scheduler delivers
to the CPU.

## File map

| Area | File | Responsibility |
| --- | --- | --- |
| Frontend | [desktop.c](../desktop.c) | CLI, SDL2 input and presentation, pacing, statistics, and the save lock. |
| Core API | [gba.h](../gba.h) | Opaque machine type and public APIs for loading, stepping, input, output, faults, and saves. |
| Machine | [gba.c](../gba.c) | Machine lifetime, reset, BIOS loading, buttons, and stepping one frame. |
| Core internals | [internal.h](../internal.h) | Shared machine state, timing constants, and interfaces between core modules. |
| CPU | [cpu.c](../cpu.c) | ARM and Thumb decoding, ALU, registers and banking, exception entry and return, and instruction bus timing. |
| BIOS | [bios.c](../bios.c) | High-level implementations of BIOS calls used in direct boot. |
| Memory | [bus.c](../bus.c) | Address decoding, memory mirrors, width-sensitive accesses, and I/O register behavior. |
| Scheduling | [timing.c](../timing.c) | Master clock, wait states, timers, DMA arbitration, keypad IRQs, and CPU scheduling. |
| LCD | [display.c](../display.c) | Scanline and frame boundaries, display status, and LCD-driven IRQ and DMA requests. |
| Rendering | [video.c](../video.c) | Backgrounds, sprites, windows, blending, mosaic, and framebuffer composition. |
| Audio | [audio.c](../audio.c) | Sound registers, PSG voices, Direct Sound FIFOs, mixing, and the core PCM buffer. |
| Cartridge | [cartridge.c](../cartridge.c) | Loads ROMs from files or memory and installs the cartridge before reset. |
| Persistence | [save.c](../save.c) | Save-type detection, SRAM, Flash and EEPROM protocols, and atomic file writeback. |
| Demo | [demo.py](../demo.py) | Generates the original Square Chase ROM with ARM startup and Thumb gameplay. |
| Core tests | [tests.c](../tests.c) | Tests CPU and peripheral behavior, BIOS and saves, and Square Chase gameplay. |
| Desktop tests | [desktop_tests.py](../desktop_tests.py) | Exercises CLI save preservation, concurrent locking, and audio statistics. |
| Build | [Makefile](../Makefile) | Builds the frontend and core tests, generates the demo ROM, and runs test targets. |
| Repository | [.gitignore](../.gitignore) | Excludes generated executables and local ROM, firmware, and save data. |
| User guide | [README.md](../README.md) | Build, launch, controls, save use, verification, and hardware limits. |
| Developer guide | [docs/architecture.md](architecture.md) | Architecture, execution flow, and module map. |

## How a run proceeds

1. **Parse options and create the machine.** `main()` in
   [desktop.c](../desktop.c) reads the ROM path and options such as
   `--bios`, `--save-type`, `--frames`, and `--stats`. It creates a
   machine with `gba_create()` and installs any save-type override before
   loading the cartridge.
2. **Load firmware and cartridge data.** If supplied, `gba_load_bios()`
   reads exactly 16 KiB into the machine. `gba_load_file()` reads the
   cartridge, installs its bytes, initializes its save device, and calls
   `gba_reset()`. With a BIOS, the CPU starts at the reset vector
   `0x00000000`. Direct boot starts in ARM System mode at the Game Pak
   address `0x08000000`. In direct boot, supported software interrupts
   invoke `bios_hle()` in [bios.c](../bios.c).
3. **Load existing progress.** For a save-enabled cartridge, the frontend
   acquires the adjacent `<stem>.sav.lock` before loading `<stem>.sav`.
   The lock stays held for the session. The save loader validates the
   existing file against the emulated backup device.
4. **Enter the desktop or headless loop.** The desktop polls SDL2 events,
   updates the button mask with `gba_set_buttons()`, and requests a frame.
   It clears held keys when the window loses focus. Headless mode runs the
   requested number of frames through the same core without polling
   keyboard events, opening video or audio devices, or pacing to wall time.
5. **Run the core to the next frame boundary.** `gba_run_frame()` repeats
   `scheduler_step()` until the frame counter changes or a fault occurs.
   The scheduler services pending DMA first. Otherwise it checks IRQ
   delivery and HALT state, then advances idle time or calls `cpu_step()`.
   The interpreter fetches and decodes the current ARM or Thumb instruction,
   updates registers and flags, and uses the bus for memory accesses.
   DMA also uses the bus, with its own transfer and timing rules.
6. **Advance the devices with emulated cycles.** Bus and instruction timing
   advance a shared clock. Timer overflows reload counters, can cascade into
   other timers, feed Direct Sound, and raise IRQ flags. The display counts
   scanlines, renders the visible ones, and schedules HBlank and VBlank
   events. The audio mixer generates signed 16-bit stereo PCM at 32,768 Hz.
7. **Present the frame.** The desktop copies the core’s 240×160 ARGB8888
   framebuffer into an SDL2 texture and presents it with nearest-neighbor
   integer scaling. It drains PCM with `gba_read_audio()`, converts it
   to the 32,000 Hz desktop playback rate, and queues it to SDL2 when
   audio is available.
   The frontend uses the host clock to pace frames and calculate statistics,
   independently of the emulated clock.
8. **Exit and persist progress.** On successful completion, the frontend
   calls `gba_flush_save()` for save-enabled cartridges. Dirty backup
   memory is written to a temporary file and atomically replaces the old
   save. A failed run leaves the previous save on disk. The frontend
   releases the save lock, prints any requested statistics, and destroys
   the machine.

## Two paths through the code

**Right Arrow to guest input.** The desktop maps an SDL2 Right Arrow event
to `GBA_RIGHT` and passes the pressed mask to `gba_set_buttons()`. When
the guest reads `KEYINPUT` at `0x04000130`, [bus.c](../bus.c) returns an
active-low value. Right alone clears bit 4, so the read returns `0x03EF`.
Guest software then decides how to respond. The same button state also
feeds the keypad interrupt check.

**Guest VRAM write to a visible pixel.** A guest CPU store goes through
`bus_write()`, which maps the address into VRAM. In Mode 3, with BG2
enabled and an identity transform, the halfword at
`0x06000000 + 2 × (y × 240 + x)` is the 15-bit color for pixel `(x, y)`.
At the draw point for line `y`, [display.c](../display.c) calls
`video_scanline()` in [video.c](../video.c). The renderer combines the
enabled layers, converts the resulting colors into ARGB8888, and writes
the scanline to the framebuffer. At the frame boundary, the desktop can
present that buffer without reading VRAM itself.
