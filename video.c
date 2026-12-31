#include "internal.h"

typedef struct {
    unsigned color, layer, rank;
    bool semi;
} Pixel;

static unsigned palette_color(const Gba *gba, unsigned index)
{
    return le16(gba->palette + 2 * index) & 0x7fff;
}

static uint32_t expand(unsigned color)
{
    unsigned r = color & 31, g = (color >> 5) & 31, b = (color >> 10) & 31;
    return 0xff000000u | (((r << 3) | (r >> 2)) << 16) |
           (((g << 3) | (g >> 2)) << 8) | (b << 3) | (b >> 2);
}

static unsigned tile_pixel(const Gba *gba, unsigned base, unsigned x, unsigned y, bool wide)
{
    unsigned address = base + y * (wide ? 8 : 4) + (wide ? x : x / 2);
    if (address >= sizeof(gba->vram))
        return 0;
    unsigned value = gba->vram[address];
    return wide ? value : (value >> ((x & 1) * 4)) & 15;
}

static int text_bg(const Gba *gba, unsigned bg, unsigned x, unsigned y, unsigned cnt)
{
    unsigned size = cnt >> 14;
    x = (x + le16(gba->io + 0x10 + 4 * bg)) & (size & 1 ? 511 : 255);
    y = (y + le16(gba->io + 0x12 + 4 * bg)) & (size & 2 ? 511 : 255);
    unsigned map = (cnt >> 8) & 31;
    map += x / 256 + (y / 256) * (size & 1 ? 2 : 1);
    unsigned address = (map * 0x800 + ((y / 8 & 31) * 32 + (x / 8 & 31)) * 2) & 0xffff;
    unsigned entry = le16(gba->vram + address);
    bool wide = cnt & 128;
    unsigned tile = ((cnt >> 2) & 3) * 0x4000 + (entry & 1023) * (wide ? 64 : 32);
    unsigned index = tile_pixel(gba, tile & 0xffff, (x & 7) ^ (entry & 0x400 ? 7 : 0),
                                (y & 7) ^ (entry & 0x800 ? 7 : 0), wide);
    return index ? (int)palette_color(gba, index + (wide ? 0 : (entry >> 12) * 16)) : -1;
}

static int affine_ref(const uint8_t *reg)
{
    uint32_t value = le32(reg) & 0x0fffffff;
    return (int)((int64_t)value - (value & 0x08000000 ? 0x10000000 : 0));
}

void video_reference_write(Gba *gba, unsigned offset, unsigned width)
{
    for (unsigned bg = 0; bg < 2; ++bg)
        for (unsigned axis = 0; axis < 2; ++axis) {
            unsigned reg = 0x28 + bg * 16 + axis * 4;
            if (offset < reg + 4 && offset + width > reg) {
                int32_t value = affine_ref(gba->io + reg);
                gba->bg_reference[bg][axis] = value;
                gba->bg_mosaic_reference[bg][axis] = value;
            }
        }
}

void video_line_start(Gba *gba)
{
    if (!gba->line) {
        video_reference_write(gba, 0x28, 24);
        return;
    }
    if (gba->line >= GBA_HEIGHT)
        return;
    unsigned span = 1 + (gba->io[0x4c] >> 4);
    for (unsigned bg = 0; bg < 2; ++bg)
        for (unsigned axis = 0; axis < 2; ++axis) {
            unsigned reg = 0x22 + bg * 16 + axis * 4;
            gba->bg_reference[bg][axis] += (int16_t)le16(gba->io + reg);
            if (gba->line % span == 0)
                gba->bg_mosaic_reference[bg][axis] = gba->bg_reference[bg][axis];
        }
}

static int transformed_bg(const Gba *gba, unsigned bg, unsigned mode,
                          unsigned x, unsigned cnt)
{
    const uint8_t *reg = gba->io + 0x20 + (bg - 2) * 16;
    const int32_t *origin = cnt & 64 ? gba->bg_mosaic_reference[bg - 2] :
                                        gba->bg_reference[bg - 2];
    int sx = (origin[0] + (int16_t)le16(reg) * (int)x) >> 8;
    int sy = (origin[1] + (int16_t)le16(reg + 4) * (int)x) >> 8;
    if (mode >= 3) {
        int width = mode == 5 ? 160 : 240, height = mode == 5 ? 128 : 160;
        if (sx < 0 || sy < 0 || sx >= width || sy >= height)
            return -1;
        unsigned offset = (unsigned)(sy * width + sx);
        unsigned page = mode != 3 && (gba->io[0] & 16) ? 0xa000 : 0;
        if (mode == 4) {
            unsigned index = gba->vram[page + offset];
            return index ? (int)palette_color(gba, index) : -1;
        }
        return (int)(le16(gba->vram + page + 2 * offset) & 0x7fff);
    }
    int size = 128 << (cnt >> 14);
    if (cnt & 0x2000) {
        sx &= size - 1;
        sy &= size - 1;
    } else if (sx < 0 || sy < 0 || sx >= size || sy >= size) {
        return -1;
    }
    unsigned map = ((cnt >> 8) & 31) * 0x800 + (unsigned)(sy / 8 * (size / 8) + sx / 8);
    unsigned tile = ((cnt >> 2) & 3) * 0x4000 + gba->vram[map & 0xffff] * 64;
    unsigned index = tile_pixel(gba, tile & 0xffff, (unsigned)sx & 7, (unsigned)sy & 7, true);
    return index ? (int)palette_color(gba, index) : -1;
}

static void objects(const Gba *gba, unsigned control, Pixel *pixels, bool *window)
{
    static const unsigned sizes[3][4][2] = {
        {{8,8}, {16,16}, {32,32}, {64,64}},
        {{16,8}, {32,8}, {32,16}, {64,32}},
        {{8,16}, {8,32}, {16,32}, {32,64}}
    };
    for (unsigned i = 0; i < 128; ++i) {
        const uint8_t *entry = gba->oam + 8 * i;
        unsigned a = le16(entry), b = le16(entry + 2), c = le16(entry + 4);
        unsigned shape = a >> 14, kind = (a >> 10) & 3;
        bool affine = a & 0x100, wide = a & 0x2000;
        if (shape == 3 || kind == 3 || (!affine && (a & 0x200)))
            continue;
        int width = (int)sizes[shape][b >> 14][0], height = (int)sizes[shape][b >> 14][1];
        bool double_size = affine && (a & 0x200);
        int box_w = width << double_size, box_h = height << double_size;
        int oy = (int)((gba->line - (a & 255)) & 255);
        if (oy >= box_h)
            continue;
        int ox = (int)(b & 511);
        if (ox >= 256)
            ox -= 512;
        int pa = 256, pb = 0, pc = 0, pd = 256;
        if (affine) {
            const uint8_t *matrix = gba->oam + ((b >> 9) & 31) * 32;
            pa = (int16_t)le16(matrix + 6);
            pb = (int16_t)le16(matrix + 14);
            pc = (int16_t)le16(matrix + 22);
            pd = (int16_t)le16(matrix + 30);
        }
        unsigned tile = c & 1023;
        if ((control & 7) >= 3 && tile < 512)
            continue;
        unsigned stride = control & 64 ? (unsigned)width / (wide ? 4 : 8) : 32;
        if (wide)
            tile &= ~1u;
        if (a & 0x1000)
            oy -= oy % (1 + (gba->io[0x4d] >> 4));
        for (int dx = ox < 0 ? -ox : 0; dx < box_w && ox + dx < GBA_WIDTH; ++dx) {
            int x = ox + dx;
            unsigned rank = ((c >> 10) & 3) * 5;
            if (kind != 2 && pixels[x].rank != 32)
                continue;
            int sx = dx, sy = oy;
            if (a & 0x1000)
                sx -= sx % (1 + (gba->io[0x4d] & 15));
            if (affine) {
                int u = sx - box_w / 2, v = sy - box_h / 2;
                sx = ((pa * u + pb * v) >> 8) + width / 2;
                sy = ((pc * u + pd * v) >> 8) + height / 2;
                if (sx < 0 || sy < 0 || sx >= width || sy >= height)
                    continue;
            } else {
                if (b & 0x1000) sx = width - 1 - sx;
                if (b & 0x2000) sy = height - 1 - sy;
            }
            unsigned index = (tile + (unsigned)(sy / 8) * stride +
                              (unsigned)(sx / 8) * (wide ? 2 : 1)) & 1023;
            unsigned color = tile_pixel(gba, 0x10000 + index * 32,
                                        (unsigned)sx & 7, (unsigned)sy & 7, wide);
            if (!color)
                continue;
            if (kind == 2)
                window[x] = true;
            else
                pixels[x] = (Pixel){palette_color(gba, 256 + color + (wide ? 0 : (c >> 12) * 16)),
                                    4, rank, kind == 1};
        }
    }
}

static bool inside(unsigned point, unsigned bounds)
{
    unsigned start = bounds >> 8, end = bounds & 255;
    return start <= end ? point >= start && point < end : point >= start || point < end;
}

static unsigned window_mask(const Gba *gba, unsigned control, unsigned x, bool obj)
{
    if (!(control & 0xe000))
        return 63;
    for (unsigned i = 0; i < 2; ++i)
        if ((control & (0x2000u << i)) &&
            inside(x, le16(gba->io + 0x40 + 2 * i)) &&
            inside(gba->line, le16(gba->io + 0x44 + 2 * i)))
            return gba->io[0x48 + i];
    return gba->io[0x4a + (obj && (control & 0x8000) ? 1 : 0)];
}

static unsigned clamp16(unsigned value)
{
    return value > 16 ? 16 : value;
}

static unsigned blend(const Gba *gba, Pixel top, Pixel below, unsigned mask)
{
    unsigned cnt = le16(gba->io + 0x50), effect = (cnt >> 6) & 3;
    bool alpha = (mask & 32) && (top.semi || (effect == 1 && (cnt & (1u << top.layer)))) &&
                 (cnt & (0x100u << below.layer));
    bool brightness = (mask & 32) && effect >= 2 && (cnt & (1u << top.layer));
    if (!alpha && !brightness)
        return top.color;
    unsigned result = 0;
    unsigned a = clamp16(gba->io[0x52] & 31), b = clamp16(gba->io[0x53] & 31);
    unsigned y = clamp16(gba->io[0x54] & 31);
    for (unsigned shift = 0; shift < 15; shift += 5) {
        unsigned v = (top.color >> shift) & 31;
        if (alpha) {
            v = (v * a + ((below.color >> shift) & 31) * b) / 16;
            if (v > 31)
                v = 31;
        } else if (effect == 2) {
            v += (31 - v) * y / 16;
        } else {
            v -= v * y / 16;
        }
        result |= v << shift;
    }
    return result;
}

void video_scanline(Gba *gba)
{
    unsigned control = le16(gba->io), mode = control & 7;
    uint32_t *row = gba->pixels + gba->line * GBA_WIDTH;
    if (control & 128) {
        for (unsigned x = 0; x < GBA_WIDTH; ++x)
            row[x] = 0xffffffff;
        return;
    }

    Pixel sprite[GBA_WIDTH];
    bool objwin[GBA_WIDTH] = {false};
    for (unsigned x = 0; x < GBA_WIDTH; ++x)
        sprite[x] = (Pixel){.rank = 32};
    if (control & 0x1000)
        objects(gba, control, sprite, objwin);
    Pixel backdrop = {palette_color(gba, 0), 5, 32, false};
    unsigned enabled = (control >> 8) & (mode == 0 ? 15 : mode == 1 ? 7 :
                                        mode <= 5 ? (mode == 2 ? 12 : 4) : 0);
    for (unsigned x = 0; x < GBA_WIDTH; ++x) {
        unsigned mask = window_mask(gba, control, x, objwin[x]);
        Pixel top = backdrop, below = backdrop;
        if ((mask & 16) && sprite[x].rank < top.rank)
            top = sprite[x];
        for (unsigned bg = 0; bg < 4; ++bg) {
            if (!(enabled & mask & (1u << bg)))
                continue;
            unsigned cnt = le16(gba->io + 8 + 2 * bg);
            unsigned rank = (cnt & 3) * 5 + bg + 1;
            if (rank >= below.rank)
                continue;
            unsigned sx = x, sy = gba->line;
            if (cnt & 64) {
                sx -= sx % (1 + (gba->io[0x4c] & 15));
                sy -= sy % (1 + (gba->io[0x4c] >> 4));
            }
            int color = mode == 0 || (mode == 1 && bg < 2) ?
                        text_bg(gba, bg, sx, sy, cnt) : transformed_bg(gba, bg, mode, sx, cnt);
            if (color < 0)
                continue;
            Pixel next = {(unsigned)color, bg, rank, false};
            if (rank < top.rank) {
                below = top;
                top = next;
            } else {
                below = next;
            }
        }
        row[x] = expand(blend(gba, top, below, mask));
    }
}
