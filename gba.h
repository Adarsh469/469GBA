#ifndef GBA_H
#define GBA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { GBA_WIDTH = 240, GBA_HEIGHT = 160, GBA_AUDIO_RATE = 32768 };
enum {
    GBA_A = 1, GBA_B = 2, GBA_SELECT = 4, GBA_START = 8,
    GBA_RIGHT = 16, GBA_LEFT = 32, GBA_UP = 64, GBA_DOWN = 128,
    GBA_R = 256, GBA_L = 512
};

typedef struct Gba Gba;
typedef enum {
    GBA_FAULT_NONE, GBA_FAULT_FETCH, GBA_FAULT_OPCODE, GBA_FAULT_DATA, GBA_FAULT_SWI
} GbaFaultKind;
typedef struct {
    GbaFaultKind kind;
    uint32_t address, opcode, data_address;
    bool thumb, has_opcode;
} GbaFault;

typedef enum {
    GBA_SAVE_AUTO, GBA_SAVE_NONE, GBA_SAVE_SRAM, GBA_SAVE_FLASH64,
    GBA_SAVE_FLASH128, GBA_SAVE_EEPROM512, GBA_SAVE_EEPROM8K
} GbaSaveType;

Gba *gba_create(void);
void gba_destroy(Gba *gba);
/* A successful load copies the cartridge and resets the machine. */
bool gba_load_rom(Gba *gba, const void *data, size_t size);
bool gba_load_file(Gba *gba, const char *path);
/* Set an override before loading a cartridge. */
bool gba_set_save_type(Gba *gba, GbaSaveType type);
bool gba_has_save(const Gba *gba);
bool gba_load_save(Gba *gba, const char *path);
bool gba_flush_save(Gba *gba, const char *path);
bool gba_load_bios(Gba *gba, const char *path);
void gba_reset(Gba *gba);
void gba_set_buttons(Gba *gba, uint16_t pressed);
bool gba_run_frame(Gba *gba);
const GbaFault *gba_fault(const Gba *gba);
/* Row-major, opaque ARGB8888. */
size_t gba_read_audio(Gba *gba, int16_t *stereo, size_t frames);
const uint32_t *gba_framebuffer(const Gba *gba);

#endif
