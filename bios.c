#include "internal.h"

#include <string.h>

static bool copy(Gba *gba, bool fast)
{
    const uint32_t *r = gba->cpu.r;
    unsigned width = fast || (r[2] & 0x04000000) ? 4 : 2;
    unsigned count = r[2] & 0x1fffff;
    if (fast)
        count = (count + 7) & ~7u;
    if (r[0] < 0x02000000)
        return true;
    uint32_t src = r[0], dst = r[1] & ~(width - 1), value = 0;
    bool fill = r[2] & 0x01000000;
    for (unsigned i = 0; i < count; ++i) {
        gba->step_cycles += bus_cycles(gba, src, width, i != 0 && !fill) +
                            bus_cycles(gba, dst, width, i != 0);
        if (!fill || !i) {
            uint32_t aligned = src >> 24 >= 14 ? src : src & ~(width - 1);
            if (!bus_read(gba, aligned, width, &value)) {
                gba->fault.kind = GBA_FAULT_DATA;
                gba->fault.data_address = src;
                return false;
            }
            unsigned rotate = width == 2 ? (src & 1) * 8 : 0;
            if (rotate)
                value = (value >> rotate) | (value << (32 - rotate));
        }
        if (!bus_write(gba, dst, width, value)) {
            gba->fault.kind = GBA_FAULT_DATA;
            gba->fault.data_address = dst;
            return false;
        }
        if (!fill)
            src += width;
        dst += width;
    }
    return true;
}

static bool stream_read(Gba *gba, uint32_t *address, unsigned width, uint32_t *value)
{
    if (!bus_read(gba, *address, width, value)) {
        gba->fault.kind = GBA_FAULT_DATA;
        gba->fault.data_address = *address;
        return false;
    }
    gba->step_cycles += bus_cycles(gba, *address, width, true);
    *address += width;
    return true;
}

typedef struct {
    uint32_t address;
    unsigned count, width, pending;
} Stream;

static bool stream_write(Gba *gba, Stream *stream, unsigned value)
{
    unsigned lane = stream->count++ & (stream->width - 1);
    stream->pending |= (value & 255) << (lane * 8);
    if (lane + 1 != stream->width)
        return true;
    uint32_t address = stream->address + stream->count - stream->width;
    gba->step_cycles += bus_cycles(gba, address, stream->width, true);
    if (!bus_write(gba, address, stream->width, stream->pending)) {
        gba->fault.kind = GBA_FAULT_DATA;
        gba->fault.data_address = address;
        return false;
    }
    stream->pending = 0;
    return true;
}

static bool decompress(Gba *gba, unsigned call)
{
    uint32_t src = gba->cpu.r[0] & ~3u, header;
    unsigned width = call == 0x12 || call == 0x15 || call == 0x17 || call == 0x18 ? 2 : 1;
    Stream out = {.address = gba->cpu.r[1] & ~(width - 1), .width = width};
    if (!stream_read(gba, &src, 4, &header))
        return false;
    unsigned size = header >> 8;
    if (call >= 0x16) {
        unsigned unit = call == 0x18 ? 2 : 1, previous = 0;
        while (out.count + unit <= size) {
            uint32_t delta;
            if (!stream_read(gba, &src, unit, &delta))
                return false;
            previous += delta;
            for (unsigned i = 0; i < unit; ++i)
                if (!stream_write(gba, &out, previous >> (8 * i)))
                    return false;
        }
    } else if (call == 0x14 || call == 0x15) {
        while (out.count < size) {
            uint32_t control, byte = 0;
            if (!stream_read(gba, &src, 1, &control))
                return false;
            bool run = control & 128;
            if (run && !stream_read(gba, &src, 1, &byte))
                return false;
            unsigned length = (control & 127) + (run ? 3 : 1);
            while (length-- && out.count < size) {
                if ((!run && !stream_read(gba, &src, 1, &byte)) || !stream_write(gba, &out, byte))
                    return false;
            }
        }
    } else {
        uint8_t history[4096] = {0};
        while (out.count < size) {
            uint32_t flags;
            if (!stream_read(gba, &src, 1, &flags))
                return false;
            for (unsigned bit = 128; bit && out.count < size; bit >>= 1) {
                uint32_t byte, low;
                if (!stream_read(gba, &src, 1, &byte))
                    return false;
                if (flags & bit) {
                    if (!stream_read(gba, &src, 1, &low))
                        return false;
                    unsigned distance = ((byte & 15) << 8) + low + 1;
                    unsigned length = (byte >> 4) + 3;
                    while (length-- && out.count < size) {
                        byte = history[(out.count - distance) & 4095];
                        history[out.count & 4095] = (uint8_t)byte;
                        if (!stream_write(gba, &out, byte))
                            return false;
                    }
                } else {
                    history[out.count & 4095] = (uint8_t)byte;
                    if (!stream_write(gba, &out, byte))
                        return false;
                }
            }
        }
    }
    return !(out.count & 1) || width == 1 || stream_write(gba, &out, 0);
}

static bool bit_unpack(Gba *gba)
{
    const uint32_t *r = gba->cpu.r;
    uint32_t src = r[0], info = r[2], bytes, from, to, base;
    Stream out = {.address = r[1] & ~3u, .width = 4};
    if (!stream_read(gba, &info, 2, &bytes) || !stream_read(gba, &info, 1, &from) ||
        !stream_read(gba, &info, 1, &to) || !stream_read(gba, &info, 4, &base))
        return false;
    if (!(from == 1 || from == 2 || from == 4 || from == 8) ||
        !(to == 1 || to == 2 || to == 4 || to == 8 || to == 16 || to == 32))
        return false;
    uint32_t word = 0, from_mask = (1u << from) - 1, to_mask = UINT32_MAX >> (32 - to);
    unsigned used = 0;
    while (bytes--) {
        uint32_t byte;
        if (!stream_read(gba, &src, 1, &byte))
            return false;
        for (unsigned i = 0; i < 8; i += from) {
            uint32_t value = (byte >> i) & from_mask;
            if (value || (base >> 31))
                value += base & 0x7fffffff;
            word |= (value & to_mask) << used;
            used += to;
            if (used == 32) {
                for (unsigned j = 0; j < 4; ++j)
                    if (!stream_write(gba, &out, word >> (8 * j)))
                        return false;
                word = used = 0;
            }
        }
    }
    return true;
}

static bool huffman(Gba *gba)
{
    uint32_t src = gba->cpu.r[0] & ~3u, header, size;
    Stream out = {.address = gba->cpu.r[1] & ~3u, .width = 4};
    if (!stream_read(gba, &src, 4, &header))
        return false;
    unsigned bits = header & 15;
    if (!(bits == 4 || bits == 8) || !stream_read(gba, &src, 1, &size))
        return false;
    uint32_t tree = src - 1;
    src = tree + (size + 1) * 2;
    uint32_t word = 0, node = tree + 1;
    unsigned remaining = 0, packed = 0, used = 0;
    while (out.count < (header >> 8)) {
        if (!remaining) {
            if (!stream_read(gba, &src, 4, &word))
                return false;
            remaining = 32;
        }
        unsigned edge = (word >> --remaining) & 1;
        uint32_t descriptor, address = node;
        if (!stream_read(gba, &address, 1, &descriptor))
            return false;
        node = (node & ~1u) + 2 * ((descriptor & 63) + 1) + edge;
        if (node >= tree + (size + 1) * 2) {
            gba->fault.kind = GBA_FAULT_DATA;
            gba->fault.data_address = node;
            return false;
        }
        if (descriptor & (128u >> edge)) {
            uint32_t value;
            if (!stream_read(gba, &node, 1, &value))
                return false;
            packed |= (value & ((1u << bits) - 1)) << used;
            node = tree + 1;
            used += bits;
            if (used == 8) {
                if (!stream_write(gba, &out, packed))
                    return false;
                packed = used = 0;
            }
        }
    }
    while (out.count & 3)
        if (!stream_write(gba, &out, 0))
            return false;
    return true;
}

static int sine(unsigned angle)
{
    static const int16_t quarter[65] = {
        0, 402, 804, 1205, 1606, 2006, 2404, 2801,
        3196, 3590, 3981, 4370, 4756, 5139, 5520, 5897,
        6270, 6639, 7005, 7366, 7723, 8076, 8423, 8765,
        9102, 9434, 9760, 10080, 10394, 10702, 11003, 11297,
        11585, 11866, 12140, 12406, 12665, 12916, 13160, 13395,
        13623, 13842, 14053, 14256, 14449, 14635, 14811, 14978,
        15137, 15286, 15426, 15557, 15679, 15791, 15893, 15986,
        16069, 16143, 16207, 16261, 16305, 16340, 16364, 16379,
        16384,
    };
    unsigned phase = angle & 63;
    unsigned position = angle & 64 ? 64 - phase : phase;
    return angle & 128 ? -quarter[position] : quarter[position];
}

static bool affine_set(Gba *gba, bool object)
{
    const uint32_t *r = gba->cpu.r;
    uint32_t src = r[0], dst = r[1];
    unsigned stride = object ? r[3] : 2;
    for (uint32_t i = 0; i < r[2]; ++i) {
        uint32_t cx = 0, cy = 0, screen_x = 0, screen_y = 0, sx, sy, angle, padding;
        if (!object &&
            (!stream_read(gba, &src, 4, &cx) || !stream_read(gba, &src, 4, &cy) ||
             !stream_read(gba, &src, 2, &screen_x) || !stream_read(gba, &src, 2, &screen_y)))
            return false;
        if (!stream_read(gba, &src, 2, &sx) || !stream_read(gba, &src, 2, &sy) ||
            !stream_read(gba, &src, 2, &angle) || !stream_read(gba, &src, 2, &padding))
            return false;
        int sn = sine(angle >> 8), cs = sine((angle >> 8) + 64);
        int32_t matrix[] = {
            (cs * (int16_t)sx) >> 14, -(sn * (int16_t)sx >> 14),
            (sn * (int16_t)sy) >> 14, (cs * (int16_t)sy) >> 14
        };
        for (unsigned j = 0; j < 4; ++j) {
            bus_write(gba, dst, 2, (uint16_t)matrix[j]);
            gba->step_cycles += bus_cycles(gba, dst, 2, j != 0 && stride == 2);
            dst += stride;
        }
        if (!object) {
            uint32_t x = cx - (uint32_t)(matrix[0] * (int16_t)screen_x) -
                              (uint32_t)(matrix[1] * (int16_t)screen_y);
            uint32_t y = cy - (uint32_t)(matrix[2] * (int16_t)screen_x) -
                              (uint32_t)(matrix[3] * (int16_t)screen_y);
            bus_write(gba, dst, 4, x);
            bus_write(gba, dst + 4, 4, y);
            dst += 8;
        }
    }
    return true;
}

static int32_t arctan(int32_t tangent, uint32_t *square, uint32_t *coefficient)
{
    static const unsigned constants[] = {0x390, 0x91c, 0xfb6, 0x16aa, 0x2081, 0x3651, 0xa2f9};
    uint32_t raw = (uint32_t)tangent;
    int32_t a = -((int32_t)(raw * raw) >> 14);
    uint32_t b = 0xa9;
    for (unsigned i = 0; i < sizeof(constants) / sizeof(*constants); ++i)
        b = (uint32_t)((int32_t)((uint32_t)a * b) >> 14) + constants[i];
    *square = (uint32_t)a;
    *coefficient = b;
    return (int32_t)(raw * b) >> 16;
}

static uint32_t arctan2(uint32_t *r)
{
    int64_t x = (int32_t)r[0], y = (int32_t)r[1];
    r[3] = 0x170;
    if (!y)
        return x < 0 ? 0x8000 : 0;
    if (!x)
        return y < 0 ? 0xc000 : 0x4000;
    int64_t ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    int32_t ratio = (int32_t)(ax >= ay ? y * 16384 / x : x * 16384 / y);
    uint32_t coefficient;
    int32_t angle = arctan(ratio, &r[1], &coefficient);
    if (ax >= ay)
        return (uint16_t)(angle + (x < 0 ? 0x8000 : 0));
    return (uint16_t)((y < 0 ? 0xc000 : 0x4000) - angle);
}

bool bios_hle(Gba *gba, unsigned call)
{
    uint32_t *r = gba->cpu.r;
    gba->bios_latch = 0xe3a02004;
    switch (call) {
    case 0: {
        bool ram = gba->iwram[0x7ffa] != 0;
        gba->bios_latch = 0xe129f000;
        memset(gba->iwram + 0x7e00, 0, 0x200);
        memset(&gba->cpu, 0, sizeof(gba->cpu));
        gba->cpu.cpsr = 0x1f;
        gba->cpu.r[13] = 0x03007f00;
        gba->cpu.bank[2][5] = 0x03007fa0;
        gba->cpu.bank[3][5] = 0x03007fe0;
        gba->cpu.r[15] = ram ? 0x02000000 : ROM_BASE;
        gba->cpu.branched = true;
        return true;
    }
    case 1: {
        unsigned flags = r[0];
        gba->io[0] = 0x80;
        gba->io[1] = 0;
        if (flags & 1) memset(gba->ewram, 0, sizeof(gba->ewram));
        if (flags & 2) memset(gba->iwram, 0, 0x7e00);
        if (flags & 4) memset(gba->palette, 0, sizeof(gba->palette));
        if (flags & 8) memset(gba->vram, 0, sizeof(gba->vram));
        if (flags & 16) memset(gba->oam, 0, sizeof(gba->oam));
        if (flags & 32) memset(gba->io + 0x120, 0, 16);
        if (flags & 64) audio_write(gba, 0x84, 0);
        if (flags & 128) {
            memset(gba->io + 2, 0, 0x5e);
            video_reference_write(gba, 0x28, 24);
            memset(gba->io + 0xb0, 0, 0x60);
            memset(gba->io + 0x200, 0, 10);
            gba->irq_due = 0;
            memset(gba->dma, 0, sizeof(gba->dma));
            memset(gba->timers, 0, sizeof(gba->timers));
            gba->io[0x21] = gba->io[0x27] = gba->io[0x31] = gba->io[0x37] = 1;
        }
        return true;
    }
    case 2: case 3:
        gba->halted = true;
        return true;
    case 4: case 5: {
        unsigned mask = call == 5 ? 1 : r[1] & 0x3fff;
        uint32_t flags;
        bus_read(gba, 0x03007ff8, 2, &flags);
        if (call == 5 || r[0])
            flags &= ~mask;
        else if (flags & mask) {
            bus_write(gba, 0x03007ff8, 2, flags & ~mask);
            return true;
        }
        bus_write(gba, 0x03007ff8, 2, flags);
        gba->io[0x208] = 1;
        gba->wait_irq = (uint16_t)mask;
        gba->halted = mask != 0;
        return true;
    }
    case 6: case 7: {
        int64_t numerator = (int32_t)r[call == 7], denominator = (int32_t)r[call == 6];
        int64_t quotient = denominator ? numerator / denominator : numerator < 0 ? -1 : 1;
        r[0] = (uint32_t)quotient;
        r[1] = (uint32_t)(denominator ? numerator % denominator : numerator);
        r[3] = (uint32_t)(quotient < 0 ? -quotient : quotient);
        return true;
    }
    case 8: {
        unsigned root = 0;
        for (unsigned bit = 0x8000; bit; bit >>= 1) {
            unsigned candidate = root | bit;
            if (candidate * candidate <= r[0])
                root = candidate;
        }
        r[0] = root;
        return true;
    }
    case 9: r[0] = (uint32_t)arctan((int32_t)r[0], &r[1], &r[3]); return true;
    case 10: r[0] = arctan2(r); return true;
    case 0x0b: case 0x0c: return copy(gba, call == 0x0c);
    case 0x0e: case 0x0f: return affine_set(gba, call == 0x0f);
    case 0x10: return bit_unpack(gba);
    case 0x11: case 0x12: case 0x14: case 0x15: case 0x16: case 0x17: case 0x18:
        return decompress(gba, call);
    case 0x13: return huffman(gba);
    case 0x19:
        gba->io[0x88] = 0;
        gba->io[0x89] = (gba->io[0x89] & 0xc0) | (r[0] ? 2 : 0);
        return true;
    default:
        gba->fault.kind = GBA_FAULT_SWI;
        gba->fault.data_address = call;
        return false;
    }
}
