#include "internal.h"

#include <stdio.h>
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
    if (gba->has_bios) {
        gba->cpu.cpsr = 0xd3;
        gba->cpu.r[13] = gba->cpu.r[15] = 0;
    } else {
        gba->cpu.bank[2][5] = 0x03007fa0;
        gba->cpu.bank[3][5] = 0x03007fe0;
    }
    gba->executing = gba->cpu.r[15];
    gba->bios_latch = gba->has_bios ? 0 : 0xe129f000;
    gba->open_bus = 0;
    gba->mem_control = 0x0d000020;
    gba->clocked_cpu = false;
    gba->prefetch_cycles = 0;
    gba->prefetch_address = 0;
    gba->fault = (GbaFault){0};
    memset(gba->ewram, 0, sizeof(gba->ewram));
    memset(gba->iwram, 0, sizeof(gba->iwram));
    memset(gba->io, 0, sizeof(gba->io));
    gba->io[0x21] = gba->io[0x27] = gba->io[0x31] = gba->io[0x37] = 1;
    gba->io[0x89] = 2;
    memset(&gba->audio, 0, sizeof(gba->audio));
    memset(gba->palette, 0, sizeof(gba->palette));
    memset(gba->vram, 0, sizeof(gba->vram));
    memset(gba->oam, 0, sizeof(gba->oam));
    gba->save.unlock = gba->save.command = gba->save.bank = 0;
    gba->save.eeprom_input = gba->save.eeprom_output = 0;
    gba->save.id = false;
    gba->pressed = 0;
    gba->line = gba->cycle = 0;
    gba->cycles = gba->frames = 0;
    gba->halted = gba->key_match = gba->fetch_sequential = gba->hle_irq = false;
    gba->wait_irq = 0;
    gba->irq_due = 0;
    memset(gba->bg_reference, 0, sizeof(gba->bg_reference));
    memset(gba->bg_mosaic_reference, 0, sizeof(gba->bg_mosaic_reference));
    memset(gba->timers, 0, sizeof(gba->timers));
    memset(gba->dma, 0, sizeof(gba->dma));
    for (size_t i = 0; i < GBA_WIDTH * GBA_HEIGHT; ++i)
        gba->pixels[i] = 0xff000000u;
}

void gba_set_buttons(Gba *gba, uint16_t pressed)
{
    gba->pressed = pressed & 0x3ff;
    keypad_check(gba);
}

bool gba_run_frame(Gba *gba)
{
    if (gba->fault.kind != GBA_FAULT_NONE)
        return false;
    uint64_t frame = gba->frames;
    do {
        scheduler_step(gba);
        if (gba->fault.kind != GBA_FAULT_NONE)
            return false;
    } while (gba->frames == frame);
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

bool gba_load_bios(Gba *gba, const char *path)
{
    uint8_t data[sizeof(gba->bios)];
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    bool ok = fread(data, 1, sizeof(data), file) == sizeof(data) &&
              fgetc(file) == EOF && !ferror(file);
    if (fclose(file) != 0 || !ok)
        return false;
    memcpy(gba->bios, data, sizeof(data));
    gba->has_bios = true;
    gba_reset(gba);
    return true;
}
