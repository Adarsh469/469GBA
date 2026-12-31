#include "internal.h"

static bool bitmap_mode(const Gba *gba)
{
    unsigned mode = gba->io[0] & 7;
    return mode >= 3 && mode <= 5;
}

static bool vram_hole(const Gba *gba, uint32_t address)
{
    unsigned offset = address & 0x1ffff;
    return offset >= 0x18000 && offset < 0x1c000 && bitmap_mode(gba);
}

static unsigned vram_offset(uint32_t address)
{
    unsigned offset = address & 0x1ffff;
    return offset >= 0x18000 ? offset - 0x8000 : offset;
}

static uint8_t open_byte(Gba *gba, uint32_t address)
{
    uint32_t pc = gba->executing, ahead, value = gba->open_bus;
    if (!(gba->cpu.cpsr & 32)) {
        if (bus_fetch(gba, pc + 8, 4, &ahead))
            value = ahead;
    } else if (bus_fetch(gba, pc + 4, 2, &ahead)) {
        unsigned region = pc >> 24;
        if (region == 0 || region == 7) {
            uint32_t pair;
            if (bus_fetch(gba, (pc + 4) & ~3u, 4, &pair))
                value = pair;
        } else if (region == 3) {
            uint32_t old;
            if (bus_fetch(gba, pc + 2, 2, &old))
                value = pc & 2 ? old | (ahead << 16) : ahead | (old << 16);
        } else {
            value = ahead * 0x10001u;
        }
    }
    return (uint8_t)(value >> (8 * (address & 3)));
}

/* Zero entries are open bus. 0x10000 marks an implemented zero read. */
static unsigned io_read_mask(unsigned offset)
{
    static const uint32_t masks[0x302 / 2] = {
        [0x000 / 2] = 0xffff, [0x002 / 2] = 1,
        [0x008 / 2] = 0xdfff, [0x00a / 2] = 0xdfff,
        [0x00c / 2] = 0xffff, [0x00e / 2] = 0xffff,
        [0x048 / 2] = 0x3f3f, [0x04a / 2] = 0x3f3f,
        [0x050 / 2] = 0x3fff, [0x052 / 2] = 0x1f1f,
        [0x060 / 2] = 0x007f, [0x062 / 2] = 0xffc0,
        [0x064 / 2] = 0x4000, [0x066 / 2] = 0x10000,
        [0x068 / 2] = 0xffc0, [0x06a / 2] = 0x10000,
        [0x06c / 2] = 0x4000, [0x06e / 2] = 0x10000,
        [0x070 / 2] = 0x00e0, [0x072 / 2] = 0xe000,
        [0x074 / 2] = 0x4000, [0x076 / 2] = 0x10000,
        [0x078 / 2] = 0xff00, [0x07a / 2] = 0x10000,
        [0x07c / 2] = 0x40ff, [0x07e / 2] = 0x10000,
        [0x080 / 2] = 0xff77, [0x082 / 2] = 0x770f,
        [0x084 / 2] = 0x008f, [0x086 / 2] = 0x10000,
        [0x088 / 2] = 0xc3ff, [0x08a / 2] = 0x10000,
        [0x0b8 / 2] = 0x10000, [0x0ba / 2] = 0xf7e0,
        [0x0c4 / 2] = 0x10000, [0x0c6 / 2] = 0xf7e0,
        [0x0d0 / 2] = 0x10000, [0x0d2 / 2] = 0xf7e0,
        [0x0dc / 2] = 0x10000, [0x0de / 2] = 0xffe0,
        [0x102 / 2] = 0x00c3, [0x106 / 2] = 0x00c7,
        [0x10a / 2] = 0x00c7, [0x10e / 2] = 0x00c7,
        [0x120 / 2] = 0xffff, [0x122 / 2] = 0xffff, [0x124 / 2] = 0xffff,
        [0x126 / 2] = 0xffff, [0x128 / 2] = 0xffff, [0x12a / 2] = 0xffff,
        [0x132 / 2] = 0xc3ff, [0x134 / 2] = 0xc1ff, [0x136 / 2] = 0x10000,
        [0x140 / 2] = 0x0047, [0x150 / 2] = 0xffff, [0x152 / 2] = 0xffff,
        [0x154 / 2] = 0xffff, [0x156 / 2] = 0xffff, [0x158 / 2] = 0x000f,
        [0x200 / 2] = 0x3fff, [0x202 / 2] = 0x3fff, [0x204 / 2] = 0x5fff,
        [0x206 / 2] = 0x10000, [0x208 / 2] = 1, [0x20a / 2] = 0x10000,
        [0x300 / 2] = 1
    };
    return offset < sizeof(masks) / sizeof(*masks) * 2 ? masks[offset / 2] : 0;
}

static bool read_byte(Gba *gba, uint32_t address, uint8_t *out)
{
    unsigned offset = address & 0xffffff;
    switch (address >> 24) {
    case 0:
        if (offset >= sizeof(gba->bios))
            break;
        *out = gba->has_bios && gba->executing < sizeof(gba->bios) ? gba->bios[offset] :
               (uint8_t)(gba->bios_latch >> (8 * (offset & 3)));
        return true;
    case 2: *out = gba->ewram[offset & 0x3ffff]; return true;
    case 3: *out = gba->iwram[offset & 0x7fff]; return true;
    case 4:
        if ((offset & 0xfffc) == 0x0800) {
            *out = (uint8_t)(gba->mem_control >> (8 * (offset & 3)));
            return true;
        }
        if (offset >= sizeof(gba->io)) {
            *out = open_byte(gba, address);
            return true;
        }
        if (offset >= 0x100 && offset < 0x110 && !(offset & 2)) {
            *out = (uint8_t)(gba->timers[(offset - 0x100) / 4].counter >> (8 * (offset & 1)));
            return true;
        }
        if (offset >= 0x90 && offset < 0xa0) {
            *out = gba->audio.wave[!(gba->io[0x70] & 64)][offset - 0x90];
            return true;
        }
        switch (offset) {
        case 0x84:
            *out = gba->io[0x84] & 128;
            for (unsigned i = 0; i < 4; ++i)
                if (gba->audio.psg[i].enabled)
                    *out |= 1u << i;
            return true;
        case 4: *out = (uint8_t)display_status(gba); return true;
        case 5: *out = gba->io[5]; return true;
        case 6: *out = (uint8_t)gba->line; return true;
        case 7: *out = 0; return true;
        case 0x130: *out = (uint8_t)(0x3ff ^ gba->pressed); return true;
        case 0x131: *out = (uint8_t)((0x3ff ^ gba->pressed) >> 8); return true;
        default: {
            unsigned mask = io_read_mask(offset);
            if (mask) {
                *out = (uint8_t)(gba->io[offset] & (mask >> (8 * (offset & 1))));
            } else {
                *out = open_byte(gba, address);
            }
            return true;
        }
        }
    case 5: *out = gba->palette[offset & 0x3ff]; return true;
    case 6:
        *out = vram_hole(gba, address) ? 0 : gba->vram[vram_offset(address)];
        return true;
    case 7: *out = gba->oam[offset & 0x3ff]; return true;
    case 8: case 9: case 10: case 11: case 12: case 13:
        offset = address & 0x1ffffff;
        if (offset >= gba->rom_size)
            *out = (uint8_t)((offset >> 1) >> (8 * (offset & 1)));
        else
            *out = gba->rom[offset];
        return true;
    default: break;
    }
    *out = open_byte(gba, address);
    return true;
}

bool bus_read(Gba *gba, uint32_t address, unsigned width, uint32_t *value)
{
    if (width == 2 && eeprom_address(gba, address)) {
        *value = eeprom_read(gba);
        return true;
    }
    if (address >> 24 == 14 || address >> 24 == 15) {
        uint32_t byte = save_read_byte(gba, address);
        *value = byte * (width == 4 ? 0x01010101u : width == 2 ? 0x0101u : 1u);
        return true;
    }
    uint32_t result = 0;
    for (unsigned i = 0; i < width; ++i) {
        uint8_t byte;
        if (!read_byte(gba, address + i, &byte))
            return false;
        result |= (uint32_t)byte << (8 * i);
    }
    *value = result;
    return true;
}

static void write_byte(Gba *gba, uint32_t address, uint8_t value)
{
    unsigned offset = address & 0xffffff;
    switch (address >> 24) {
    case 2: gba->ewram[offset & 0x3ffff] = value; break;
    case 3: gba->iwram[offset & 0x7fff] = value; break;
    case 4:
        if (offset >= 0x60 && offset < 0xa8) {
            audio_write(gba, offset, value);
            break;
        }
        if (offset == 0x202 || offset == 0x203) {
            gba->io[offset] &= (uint8_t)~value;
            break;
        }
        if (offset == 0x301)
            gba->halted = true;
        if (offset == 0x208)
            value &= 1;
        if (offset == 0x209)
            value = 0;
        if (offset == 4)
            value &= 0x38;
        if (offset != 6 && offset != 7 && offset != 0x130 && offset != 0x131)
            gba->io[offset] = value;
        break;
    case 5: gba->palette[offset & 0x3ff] = value; break;
    case 6:
        if (!vram_hole(gba, address))
            gba->vram[vram_offset(address)] = value;
        break;
    case 7: gba->oam[offset & 0x3ff] = value; break;
    }
}

bool bus_write(Gba *gba, uint32_t address, unsigned width, uint32_t value)
{
    unsigned region = address >> 24;
    if (width == 2 && eeprom_address(gba, address)) {
        eeprom_write(gba, value);
        return true;
    }
    if (region >= 8 && region <= 13)
        return true;
    if (region == 14 || region == 15) {
        save_write_byte(gba, address, (uint8_t)value);
        return true;
    }
    if (region == 4 && (address & 0xffffff) + width > sizeof(gba->io)) {
        if ((address & 0xfffc) == 0x0800) {
            unsigned shift = (address & 3) * 8;
            uint32_t mask = (UINT32_MAX >> (32 - 8 * width)) << shift;
            gba->mem_control = (gba->mem_control & ~mask) | ((value << shift) & mask);
        }
        return true;
    }
    if (region < 2 || region > 7 || (address + width - 1) >> 24 != region)
        return true;
    if (width == 1 && region >= 5) {
        unsigned obj_start = bitmap_mode(gba) ? 0x14000 : 0x10000;
        if (region == 7 || (region == 6 && vram_offset(address) >= obj_start))
            return true;
        address &= ~1u;
        width = 2;
        value &= 0xff;
        value |= value << 8;
    }
    unsigned offset = address & 0xffffff;
    unsigned old_control = 0;
    if (region == 4 && offset <= 5 && offset + width > 5)
        old_control = gba->io[5];
    if (region == 4 && offset >= 0xb0 && offset < 0xe0)
        old_control = le16(gba->io + 0xba + (offset - 0xb0) / 12 * 12);
    if (region == 4 && offset >= 0x100 && offset < 0x110)
        old_control = gba->io[(offset & ~3u) + 2];
    for (unsigned i = 0; i < width; ++i)
        write_byte(gba, address + i, (uint8_t)(value >> (8 * i)));
    if (region == 4)
        io_written(gba, offset, width, old_control);
    return true;
}

bool bus_fetch(Gba *gba, uint32_t address, unsigned width, uint32_t *value)
{
    unsigned region = address >> 24;
    if (region >= 8 && region <= 13 &&
        (address & 0x1ffffff) + width > gba->rom_size)
        return false;
    return !(address & (width - 1)) &&
           ((region == 0 && gba->has_bios && address + width <= sizeof(gba->bios)) || region == 2 || region == 3 || (region >= 5 && region <= 13)) &&
           bus_read(gba, address, width, value);
}
