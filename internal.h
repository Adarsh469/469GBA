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
    uint32_t cpsr;
} Cpu;

struct Gba {
    uint8_t *rom;
    size_t rom_size;
    Cpu cpu;
    GbaFault fault;
    uint8_t ewram[0x40000], iwram[0x8000], io[0x400];
    uint8_t palette[0x400], vram[0x18000], oam[0x400];
    uint16_t pressed;
    unsigned line, cycle;
    uint32_t pixels[GBA_WIDTH * GBA_HEIGHT];
};

bool cpu_step(Gba *gba);
bool bus_read(const Gba *gba, uint32_t address, unsigned width, uint32_t *value);
bool bus_write(Gba *gba, uint32_t address, unsigned width, uint32_t value);
bool bus_fetch(const Gba *gba, uint32_t address, unsigned width, uint32_t *value);
bool display_tick(Gba *gba);
uint16_t display_status(const Gba *gba);

#endif
