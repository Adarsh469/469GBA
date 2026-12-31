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

bool display_tick(Gba *gba)
{
    ++gba->cycle;
    if (gba->cycle == DRAW_CYCLES && gba->line < GBA_HEIGHT)
        video_scanline(gba);
    if (gba->cycle == HBLANK_START) {
        if (gba->io[4] & 0x10)
            irq_raise(gba, 2);
        if (gba->line < GBA_HEIGHT)
            dma_request(gba, 2);
        dma_capture(gba);
    }
    if (gba->cycle == LINE_CYCLES) {
        gba->cycle = 0;
        if (++gba->line == FRAME_LINES)
            gba->line = 0;
        video_line_start(gba);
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
