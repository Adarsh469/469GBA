#ifndef INTERNAL_H
#define INTERNAL_H

#include "gba.h"

enum {
    ROM_BASE = 0x08000000, ROM_MIN = 192, ROM_MAX = 32 * 1024 * 1024,
    LINE_CYCLES = 1232, DRAW_CYCLES = 960, HBLANK_START = 1006,
    FRAME_LINES = 228
};

typedef struct {
    uint32_t r[16]; /* r15 holds the next fetch address between steps. */
    uint32_t cpsr, bank[6][7], spsr[6];
    bool branched;
} Cpu;

typedef struct {
    uint16_t counter;
    uint64_t first_tick;
} Timer;

typedef struct {
    uint32_t src, dst, latch;
    unsigned remaining;
    bool pending, sequential, capture_last;
} Dma;

typedef struct {
    uint8_t data[32], read, count;
    int8_t sample;
} AudioFifo;

typedef struct {
    uint32_t phase;
    unsigned length, volume, envelope, frequency, shadow, sweep;
    uint16_t lfsr;
    bool enabled;
} PsgChannel;

typedef struct {
    AudioFifo fifo[2];
    PsgChannel psg[4];
    int16_t samples[4096][2];
    uint8_t wave[2][16];
    unsigned read, count, sequencer;
} Audio;

typedef struct {
    GbaSaveType type, override;
    uint8_t bytes[0x20000], bits[81];
    unsigned unlock, command, bank, eeprom_input, eeprom_output, eeprom_address;
    bool dirty, id;
} Save;

struct Gba {
    uint8_t *rom;
    size_t rom_size;
    Cpu cpu;
    uint8_t bios[0x4000];
    bool has_bios;
    uint32_t executing, bios_latch, open_bus, mem_control;
    GbaFault fault;
    uint8_t ewram[0x40000], iwram[0x8000], io[0x400];
    uint8_t palette[0x400], vram[0x18000], oam[0x400];
    uint16_t pressed;
    unsigned line, cycle;
    uint64_t cycles, frames;
    unsigned step_cycles;
    bool clocked_cpu;
    unsigned prefetch_cycles;
    uint32_t prefetch_address;
    Timer timers[4];
    Dma dma[4];
    Audio audio;
    Save save;
    bool halted, key_match, fetch_sequential, hle_irq;
    uint16_t wait_irq;
    int32_t bg_reference[2][2], bg_mosaic_reference[2][2];
    uint64_t irq_due;
    uint32_t pixels[GBA_WIDTH * GBA_HEIGHT];
};

bool cpu_irq(Gba *gba);
void cpu_exception(Cpu *cpu, unsigned mode, uint32_t vector, uint32_t link);
bool bios_hle(Gba *gba, unsigned call);
bool cpu_step(Gba *gba);
bool bus_read(Gba *gba, uint32_t address, unsigned width, uint32_t *value);
bool bus_write(Gba *gba, uint32_t address, unsigned width, uint32_t value);
bool bus_fetch(Gba *gba, uint32_t address, unsigned width, uint32_t *value);
static inline unsigned le16(const uint8_t *p)
{
    return p[0] | ((unsigned)p[1] << 8);
}

static inline uint32_t le32(const uint8_t *p)
{
    return le16(p) | ((uint32_t)le16(p + 2) << 16);
}

void irq_raise(Gba *gba, unsigned mask);
void keypad_check(Gba *gba);
void dma_request(Gba *gba, unsigned timing);
void dma_capture(Gba *gba);
void dma_fifo(Gba *gba, unsigned fifo);
void io_written(Gba *gba, unsigned offset, unsigned width, unsigned old_control);
unsigned bus_cycles(const Gba *gba, uint32_t address, unsigned width, bool sequential);
void cpu_sync(Gba *gba);
/* I/O reads sample the register before the closing bus clock edge. */
static inline bool io_bus_address(uint32_t address)
{
    return address >> 24 == 4;
}
void cpu_prefetch(Gba *gba, unsigned idle);
void scheduler_step(Gba *gba);
size_t save_size(GbaSaveType type);
void save_init(Gba *gba);
uint8_t save_read_byte(const Gba *gba, unsigned offset);
void save_write_byte(Gba *gba, unsigned offset, uint8_t value);
bool eeprom_address(const Gba *gba, uint32_t address);
void eeprom_begin(Gba *gba, unsigned count);
void eeprom_write(Gba *gba, unsigned value);
unsigned eeprom_read(Gba *gba);
void video_scanline(Gba *gba);
void video_line_start(Gba *gba);
void video_reference_write(Gba *gba, unsigned offset, unsigned width);
void audio_tick(Gba *gba);
void audio_timer(Gba *gba, unsigned timer);
void audio_write(Gba *gba, unsigned offset, uint8_t value);
bool display_tick(Gba *gba);
uint16_t display_status(const Gba *gba);

#endif
