#include "internal.h"

static bool copy(Gba *gba, bool fast)
{
    const uint32_t *r = gba->cpu.r;
    unsigned width = fast || (r[2] & 0x04000000) ? 4 : 2;
    unsigned count = r[2] & 0x1fffff;
    if (fast)
        count = (count + 7) & ~7u;
    uint32_t src = r[0] & ~(width - 1), dst = r[1] & ~(width - 1), value = 0;
    bool fill = r[2] & 0x01000000;
    for (unsigned i = 0; i < count; ++i) {
        if ((!fill || !i) && !bus_read(gba, src, width, &value))
            return false;
        if (!bus_write(gba, dst, width, value))
            return false;
        if (!fill)
            src += width;
        dst += width;
    }
    return true;
}

bool bios_hle(Gba *gba, unsigned call)
{
    uint32_t *r = gba->cpu.r;
    switch (call) {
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
        int64_t quotient = denominator ? numerator / denominator : numerator < 0 ? 1 : -1;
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
    case 0x0b: case 0x0c: return copy(gba, call == 0x0c);
    default:
        gba->fault.kind = GBA_FAULT_SWI;
        gba->fault.data_address = call;
        return false;
    }
}
