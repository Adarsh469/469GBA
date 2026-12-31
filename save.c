#define _POSIX_C_SOURCE 200809L
#include "internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

size_t save_size(GbaSaveType type)
{
    switch (type) {
    case GBA_SAVE_SRAM: return 0x8000;
    case GBA_SAVE_FLASH64: return 0x10000;
    case GBA_SAVE_FLASH128: return 0x20000;
    case GBA_SAVE_EEPROM512: return 512;
    case GBA_SAVE_EEPROM8K: return 8192;
    default: return 0;
    }
}

static GbaSaveType detect(const uint8_t *rom, size_t size)
{
    static const struct {
        const char *signature;
        GbaSaveType type;
    } signatures[] = {
        {"FLASH1M_V", GBA_SAVE_FLASH128}, {"FLASH512_V", GBA_SAVE_FLASH64},
        {"FLASH_V", GBA_SAVE_FLASH64}, {"SRAM_V", GBA_SAVE_SRAM},
        {"SRAM_F_V", GBA_SAVE_SRAM}, {"EEPROM_V", GBA_SAVE_EEPROM512}
    };
    for (size_t j = 0; j < sizeof(signatures) / sizeof(*signatures); ++j) {
        const char *signature = signatures[j].signature;
        size_t length = strlen(signature);
        for (size_t i = 0; i + length <= size; ++i)
            if (rom[i] == (uint8_t)*signature && !memcmp(rom + i, signature, length))
                return signatures[j].type;
    }
    return GBA_SAVE_NONE;
}

void save_init(Gba *gba)
{
    Save *save = &gba->save;
    GbaSaveType override = save->override;
    *save = (Save){.override = override};
    save->type = override == GBA_SAVE_AUTO ? detect(gba->rom, gba->rom_size) : override;
    memset(save->bytes, 255, sizeof(save->bytes));
}

bool gba_set_save_type(Gba *gba, GbaSaveType type)
{
    if (type < GBA_SAVE_AUTO || type > GBA_SAVE_EEPROM8K || gba->rom)
        return false;
    gba->save.override = type;
    return true;
}

bool gba_has_save(const Gba *gba)
{
    return save_size(gba->save.type) != 0;
}

bool gba_load_save(Gba *gba, const char *path)
{
    Save *save = &gba->save;
    size_t expected = save_size(save->type);
    if (!expected)
        return true;
    FILE *file = fopen(path, "rb");
    if (!file)
        return errno == ENOENT;
    uint8_t *data = malloc(sizeof(save->bytes) + 1);
    size_t length = data ? fread(data, 1, sizeof(save->bytes) + 1, file) : 0;
    bool ok = data && !ferror(file);
    if (fclose(file) != 0)
        ok = false;
    bool larger = save->override == GBA_SAVE_AUTO && save->type == GBA_SAVE_EEPROM512 &&
                  length == save_size(GBA_SAVE_EEPROM8K);
    ok = ok && (length == expected || larger);
    if (ok) {
        memcpy(save->bytes, data, length);
        if (larger)
            save->type = GBA_SAVE_EEPROM8K;
        save->dirty = false;
    }
    free(data);
    return ok;
}

bool gba_flush_save(Gba *gba, const char *path)
{
    Save *save = &gba->save;
    if (!save->dirty)
        return true;
    size_t length = strlen(path);
    if (length > SIZE_MAX - 12)
        return false;
    char *tmp = malloc(length + 12);
    if (!tmp)
        return false;
    memcpy(tmp, path, length);
    memcpy(tmp + length, ".tmp.XXXXXX", 12);
    int fd = mkstemp(tmp);
    bool ok = false;
    if (fd >= 0) {
        FILE *file = fdopen(fd, "wb");
        if (file) {
            size_t size = save_size(save->type);
            ok = fwrite(save->bytes, 1, size, file) == size &&
                 fflush(file) == 0 && fsync(fd) == 0;
            if (fclose(file) != 0)
                ok = false;
        } else {
            close(fd);
        }
        if (ok)
            ok = rename(tmp, path) == 0;
        if (!ok)
            unlink(tmp);
    }
    free(tmp);
    if (ok)
        save->dirty = false;
    return ok;
}

uint8_t save_read_byte(const Gba *gba, unsigned offset)
{
    const Save *save = &gba->save;
    if (save->type == GBA_SAVE_SRAM)
        return save->bytes[offset & 0x7fff];
    if (save->type != GBA_SAVE_FLASH64 && save->type != GBA_SAVE_FLASH128)
        return 0xff;
    offset &= 0xffff;
    if (save->id && offset < 2) {
        if (save->type == GBA_SAVE_FLASH128)
            return offset ? 0x09 : 0xc2;
        return offset ? 0x1b : 0x32;
    }
    return save->bytes[save->bank * 0x10000 + offset];
}

void save_write_byte(Gba *gba, unsigned offset, uint8_t value)
{
    Save *save = &gba->save;
    if (save->type == GBA_SAVE_SRAM) {
        save->bytes[offset & 0x7fff] = value;
        save->dirty = true;
        return;
    }
    if (save->type != GBA_SAVE_FLASH64 && save->type != GBA_SAVE_FLASH128)
        return;
    offset &= 0xffff;
    unsigned index = save->bank * 0x10000 + offset;
    if (save->command == 0xa0) {
        save->bytes[index] &= value;
        save->dirty = true;
        save->command = 0;
        return;
    }
    if (save->command == 0xb0) {
        if (!offset && save->type == GBA_SAVE_FLASH128)
            save->bank = value & 1;
        save->command = 0;
        return;
    }
    if (value == 0xf0) {
        save->id = false;
        save->unlock = save->command = 0;
    } else if (!save->unlock && offset == 0x5555 && value == 0xaa) {
        save->unlock = 1;
    } else if (save->unlock == 1 && offset == 0x2aaa && value == 0x55) {
        save->unlock = 2;
    } else if (save->unlock == 2) {
        save->unlock = 0;
        if (save->command == 0x80) {
            if (value == 0x10 && offset == 0x5555) {
                memset(save->bytes, 255, save_size(save->type));
                save->dirty = true;
            } else if (value == 0x30) {
                memset(save->bytes + (index & ~0xfffu), 255, 0x1000);
                save->dirty = true;
            }
            save->command = 0;
        } else if (offset == 0x5555) {
            if (value == 0x90)
                save->id = true;
            else if (value == 0x80 || value == 0xa0 || value == 0xb0)
                save->command = value;
        }
    } else {
        save->unlock = 0;
    }
}

bool eeprom_address(const Gba *gba, uint32_t address)
{
    return (gba->save.type == GBA_SAVE_EEPROM512 || gba->save.type == GBA_SAVE_EEPROM8K) &&
           (address >> 24) == 13 && (gba->rom_size <= 0x1000000 || address >= 0x0dffff00);
}

void eeprom_begin(Gba *gba, unsigned count)
{
    Save *save = &gba->save;
    save->eeprom_input = 0;
    if (save->override == GBA_SAVE_AUTO && (count == 17 || count == 81))
        save->type = GBA_SAVE_EEPROM8K;
}

void eeprom_write(Gba *gba, unsigned value)
{
    Save *save = &gba->save;
    unsigned n = save->eeprom_input, addr_bits = save->type == GBA_SAVE_EEPROM8K ? 14 : 6;
    if (!n && !(value & 1))
        return;
    if (n >= sizeof(save->bits))
        n = 0;
    save->bits[n++] = (uint8_t)(value & 1);
    save->eeprom_input = n;
    if (n < 2)
        return;
    bool read = save->bits[1];
    if (n != 3 + addr_bits + (read ? 0 : 64))
        return;
    unsigned block = 0;
    for (unsigned i = 0; i < addr_bits; ++i)
        block = (block << 1) | save->bits[2 + i];
    save->eeprom_address = (block * 8) & (save_size(save->type) - 1);
    if (read) {
        save->eeprom_output = 68;
    } else {
        for (unsigned i = 0; i < 8; ++i) {
            unsigned byte = 0;
            for (unsigned j = 0; j < 8; ++j)
                byte = (byte << 1) | save->bits[2 + addr_bits + i * 8 + j];
            save->bytes[save->eeprom_address + i] = (uint8_t)byte;
        }
        save->dirty = true;
        save->eeprom_output = 0;
    }
    save->eeprom_input = 0;
}

unsigned eeprom_read(Gba *gba)
{
    Save *save = &gba->save;
    if (!save->eeprom_output)
        return 1;
    unsigned index = --save->eeprom_output;
    if (index >= 64)
        return 0;
    return (save->bytes[save->eeprom_address + (63 - index) / 8] >> (index & 7)) & 1;
}
