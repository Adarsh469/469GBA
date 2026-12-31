#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void install(Gba *gba, uint8_t *rom, size_t size)
{
    free(gba->rom);
    gba->rom = rom;
    gba->rom_size = size;
    save_init(gba);
    gba_reset(gba);
}

bool gba_load_rom(Gba *gba, const void *data, size_t size)
{
    if (!data || size < ROM_MIN || size > ROM_MAX)
        return false;
    uint8_t *rom = malloc(size);
    if (!rom)
        return false;
    memcpy(rom, data, size);
    install(gba, rom, size);
    return true;
}

bool gba_load_file(Gba *gba, const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    long length = -1;
    if (fseek(file, 0, SEEK_END) == 0)
        length = ftell(file);
    uint8_t *rom = NULL;
    bool ok = false;
    if (length >= ROM_MIN && length <= ROM_MAX &&
        fseek(file, 0, SEEK_SET) == 0) {
        rom = malloc((size_t)length);
        ok = rom && fread(rom, 1, (size_t)length, file) == (size_t)length;
    }
    if (fclose(file) != 0 || !ok) {
        free(rom);
        return false;
    }
    install(gba, rom, (size_t)length);
    return true;
}
