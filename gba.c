#include "internal.h"

#include <stdlib.h>
#include <string.h>

Gba *gba_create(void)
{
    Gba *gba = calloc(1, sizeof(*gba));
    if (gba)
        gba_reset(gba);
    return gba;
}

void gba_destroy(Gba *gba)
{
    if (gba) {
        free(gba->rom);
        free(gba);
    }
}

void gba_reset(Gba *gba)
{
    memset(&gba->cpu, 0, sizeof(gba->cpu));
    gba->cpu.cpsr = 0x1f; /* ARM System mode. */
    gba->cpu.r[13] = 0x03007f00;
    gba->cpu.r[15] = ROM_BASE;
    gba->fault = (GbaFault){0};
    memset(gba->ewram, 0, sizeof(gba->ewram));
    memset(gba->iwram, 0, sizeof(gba->iwram));
    memset(gba->io, 0, sizeof(gba->io));
    memset(gba->palette, 0, sizeof(gba->palette));
    memset(gba->vram, 0, sizeof(gba->vram));
    memset(gba->oam, 0, sizeof(gba->oam));
    gba->pressed = 0;
    gba->line = gba->cycle = 0;
    for (size_t i = 0; i < GBA_WIDTH * GBA_HEIGHT; ++i)
        gba->pixels[i] = 0xff000000u;
}

void gba_set_buttons(Gba *gba, uint16_t pressed)
{
    gba->pressed = pressed & 0x3ff;
}

bool gba_run_frame(Gba *gba)
{
    if (gba->fault.kind != GBA_FAULT_NONE)
        return false;
    do {
        if (!cpu_step(gba))
            return false;
    } while (!display_tick(gba));
    return true;
}

const GbaFault *gba_fault(const Gba *gba)
{
    return &gba->fault;
}

const uint32_t *gba_framebuffer(const Gba *gba)
{
    return gba->pixels;
}
