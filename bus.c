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

static bool read_byte(const Gba *gba, uint32_t address, uint8_t *out)
{
    unsigned offset = address & 0xffffff;
    switch (address >> 24) {
    case 0:
        if (!gba->has_bios || offset >= sizeof(gba->bios))
            return false;
        *out = gba->executing < sizeof(gba->bios) ? gba->bios[offset] :
               (uint8_t)(gba->bios_latch >> (8 * (offset & 3)));
        return true;
    case 2: *out = gba->ewram[offset & 0x3ffff]; return true;
    case 3: *out = gba->iwram[offset & 0x7fff]; return true;
    case 4:
        if (offset >= sizeof(gba->io))
            return false;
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
        case 6: *out = (uint8_t)gba->line; return true;
        case 7: *out = 0; return true;
        case 0x130: *out = (uint8_t)(0x3ff ^ gba->pressed); return true;
        case 0x131: *out = (uint8_t)((0x3ff ^ gba->pressed) >> 8); return true;
        default: *out = gba->io[offset]; return true;
        }
    case 5: *out = gba->palette[offset & 0x3ff]; return true;
    case 6:
        *out = vram_hole(gba, address) ? 0 : gba->vram[vram_offset(address)];
        return true;
    case 7: *out = gba->oam[offset & 0x3ff]; return true;
    case 8: case 9: case 10: case 11: case 12: case 13:
        offset = address & 0x1ffffff;
        if (offset >= gba->rom_size)
            return false;
        *out = gba->rom[offset];
        return true;
    default: return false;
    }
}

bool bus_read(const Gba *gba, uint32_t address, unsigned width, uint32_t *value)
{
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
    if (region < 2 || region > 7 || (address + width - 1) >> 24 != region ||
        (region == 4 && (address & 0xffffff) + width > sizeof(gba->io)))
        return false;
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

bool bus_fetch(const Gba *gba, uint32_t address, unsigned width, uint32_t *value)
{
    unsigned region = address >> 24;
    return !(address & (width - 1)) &&
           (region == 0 || region == 2 || region == 3 || (region >= 5 && region <= 13)) &&
           bus_read(gba, address, width, value);
}
