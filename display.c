#include "internal.h"

uint16_t display_status(const Gba *gba)
{
    unsigned status = gba->io[4] | ((unsigned)gba->io[5] << 8);
    if (gba->line >= GBA_HEIGHT && gba->line < FRAME_LINES - 1)
        status |= 1;
    if (gba->cycle >= HBLANK_START)
        status |= 2;
    if (gba->line == gba->io[5])
        status |= 4;
    return (uint16_t)status;
}

static uint32_t expand_color(unsigned color)
{
    unsigned r = color & 31, g = (color >> 5) & 31, b = (color >> 10) & 31;
    r = (r << 3) | (r >> 2);
    g = (g << 3) | (g >> 2);
    b = (b << 3) | (b >> 2);
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

static void draw_scanline(Gba *gba)
{
    unsigned control = gba->io[0] | ((unsigned)gba->io[1] << 8);
    bool bitmap = (control & 7) == 3 && (control & 0x400);
    unsigned start = gba->line * GBA_WIDTH;
    unsigned backdrop = gba->palette[0] | ((unsigned)gba->palette[1] << 8);
    for (unsigned pixel = start; pixel < start + GBA_WIDTH; ++pixel) {
        unsigned color = backdrop;
        if (control & 0x80)
            color = 0x7fff;
        else if (bitmap)
            color = gba->vram[2 * pixel] | ((unsigned)gba->vram[2 * pixel + 1] << 8);
        gba->pixels[pixel] = expand_color(color);
    }
}

bool display_tick(Gba *gba)
{
    ++gba->cycle;
    if (gba->cycle == DRAW_CYCLES && gba->line < GBA_HEIGHT)
        draw_scanline(gba);
    if (gba->cycle == HBLANK_START) {
        if (gba->io[4] & 0x10)
            irq_raise(gba, 2);
        if (gba->line < GBA_HEIGHT)
            dma_request(gba, 2);
    }
    if (gba->cycle == LINE_CYCLES) {
        gba->cycle = 0;
        if (++gba->line == FRAME_LINES)
            gba->line = 0;
        if (gba->line == GBA_HEIGHT) {
            if (gba->io[4] & 8)
                irq_raise(gba, 1);
            dma_request(gba, 1);
        }
        if (gba->line == gba->io[5] && (gba->io[4] & 0x20))
            irq_raise(gba, 4);
        return gba->line == 0;
    }
    return false;
}
