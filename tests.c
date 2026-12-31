#include "internal.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void program(Gba *gba, const uint32_t *words, size_t count)
{
    uint8_t rom[192] = {0};
    CHECK(count <= sizeof(rom) / 4);
    for (size_t i = 0; i < count; ++i)
        for (unsigned byte = 0; byte < 4; ++byte)
            rom[4 * i + byte] = (uint8_t)(words[i] >> (8 * byte));
    CHECK(gba_load_rom(gba, rom, sizeof(rom)));
}

static uint32_t read_at(Gba *gba, uint32_t address, unsigned width)
{
    uint32_t result;
    CHECK(bus_read(gba, address, width, &result));
    return result;
}

static void regressions(Gba *gba)
{
    const uint32_t ram[] = {0xe3a00007, 0xe3a01402, 0xe5810000, 0xe5912000};
    program(gba, ram, sizeof(ram) / sizeof(*ram));
    CHECK(gba->cpu.cpsr == 0x1f && gba->cpu.r[13] == 0x03007f00);
    CHECK(read_at(gba, ROM_BASE + 4, 4) == ram[1]);
    CHECK(!bus_write(gba, ROM_BASE, 4, 0));
    for (unsigned i = 0; i < 4; ++i)
        CHECK(cpu_step(gba));
    CHECK(gba->cpu.r[0] == 7 && gba->cpu.r[1] == 0x02000000);
    CHECK(gba->cpu.r[2] == 7 && gba->cpu.r[15] == ROM_BASE + 16);
    CHECK(read_at(gba, 0x02000000, 4) == 7);

    const uint32_t branch[] = {0xea000001, 0xe3a00001, 0xe3a00002,
                               0xe3a00007, 0xeafffffd};
    program(gba, branch, sizeof(branch) / sizeof(*branch));
    CHECK(cpu_step(gba) && gba->cpu.r[15] == ROM_BASE + 12);
    CHECK(cpu_step(gba) && gba->cpu.r[0] == 7 && gba->cpu.r[15] == ROM_BASE + 16);
    CHECK(cpu_step(gba) && gba->cpu.r[15] == ROM_BASE + 12);
}

static void instructions(Gba *gba)
{
    const uint32_t code[] = {
        0xe3e00102, /* MVN r0, #0x80000000 */
        0xe2901001, /* ADDS r1, r0, #1: N,V */
        0x63a02007, /* MOVVS r2,#7 */
        0x73a02063, /* MOVVC r2,#99 (skips) */
        0xe0913001, /* ADDS r3,r1,r1: Z,C,V */
        0x03a04009, /* MOVEQ r4,#9 */
        0x23a05008, /* MOVCS r5,#8 */
        0xe1b06061, /* MOVS r6,r1,RRX: N, carry clears, V stays */
        0xeb000000, /* BL +40 */
        0xeafffffe, /* loop */
        0xe28f0001, /* ADD r0,pc,#1 */
        0xe12fff10, /* BX r0 (Thumb at offset 48) */
        0x30022001, /* MOVS r0,#1; ADDS r0,#2 */
        0x47702803, /* CMP r0,#3; BX lr */
    };
    program(gba, code, sizeof(code) / sizeof(*code));
    CHECK(cpu_step(gba) && cpu_step(gba));
    CHECK((gba->cpu.cpsr >> 28) == 9 && gba->cpu.r[1] == 0x80000000);
    CHECK(cpu_step(gba) && cpu_step(gba) && gba->cpu.r[2] == 7);
    CHECK(cpu_step(gba) && (gba->cpu.cpsr >> 28) == 7);
    CHECK(cpu_step(gba) && cpu_step(gba) && gba->cpu.r[4] == 9 && gba->cpu.r[5] == 8);
    CHECK(cpu_step(gba) && gba->cpu.r[6] == 0xc0000000 && (gba->cpu.cpsr >> 28) == 9);
    CHECK(cpu_step(gba) && gba->cpu.r[14] == ROM_BASE + 36);
    CHECK(cpu_step(gba) && cpu_step(gba) && (gba->cpu.cpsr & 32));
    CHECK(cpu_step(gba) && cpu_step(gba) && cpu_step(gba));
    CHECK(gba->cpu.r[0] == 3 && (gba->cpu.cpsr >> 28) == 6);
    CHECK(cpu_step(gba) && !(gba->cpu.cpsr & 32) && gba->cpu.r[15] == ROM_BASE + 36);

    const uint32_t transfers[] = {
        0xe3a01402, /* MOV r1,#0x02000000 */
        0xe3a00080, /* MOV r0,#128 */
        0xe5c10001, /* STRB r0,[r1,#1] */
        0xe1d120d1, /* LDRSB r2,[r1,#1] */
        0xe1d130b0, /* LDRH r3,[r1] */
        0xe1e130b2, /* STRH r3,[r1,#2]! */
        0xe4914002, /* LDR r4,[r1],#2 with rotated misaligned read */
    };
    program(gba, transfers, sizeof(transfers) / sizeof(*transfers));
    for (size_t i = 0; i < sizeof(transfers) / sizeof(*transfers); ++i)
        CHECK(cpu_step(gba));
    CHECK(gba->cpu.r[2] == 0xffffff80 && gba->cpu.r[3] == 0x8000);
    CHECK(gba->cpu.r[4] == 0x80008000 && gba->cpu.r[1] == 0x02000004);
}

static void faults_and_cartridge(Gba *gba)
{
    uint8_t rom[192] = {0};
    CHECK(!gba_load_rom(gba, rom, 191));
    CHECK(!gba_load_rom(gba, rom, (size_t)ROM_MAX + 1));
    CHECK(!gba_load_rom(gba, NULL, sizeof(rom)));
    CHECK(!gba_load_file(gba, "nonexistent/invalid.gba"));
    CHECK(!gba_load_file(gba, "."));
    const uint32_t swi[] = {0xef000000};
    program(gba, swi, 1);
    CHECK(!gba_run_frame(gba));
    const GbaFault *fault = gba_fault(gba);
    CHECK(fault->kind == GBA_FAULT_OPCODE && fault->address == ROM_BASE);
    CHECK(fault->has_opcode && fault->opcode == swi[0] && !fault->thumb);
    CHECK(!gba_run_frame(gba) && fault->address == ROM_BASE);

    const uint32_t conditional[] = {0x0f000000, 0xe12fff10, 0x0000df00};
    program(gba, conditional, 3);
    gba->cpu.r[0] = ROM_BASE + 9;
    CHECK(!gba_run_frame(gba));
    CHECK(fault->kind == GBA_FAULT_OPCODE && fault->thumb && fault->has_opcode);
    CHECK(fault->address == ROM_BASE + 8 && fault->opcode == 0xdf00);
    gba_reset(gba);
    CHECK(fault->kind == GBA_FAULT_NONE);
    gba->cpu.r[0] = ROM_BASE + sizeof(rom) + 1;
    CHECK(!gba_run_frame(gba));
    CHECK(fault->kind == GBA_FAULT_FETCH && fault->thumb && !fault->has_opcode);
    CHECK(fault->address == ROM_BASE + sizeof(rom));

    uint8_t *max = calloc(ROM_MAX, 1);
    CHECK(max);
    max[ROM_MAX - 1] = 0xb7;
    CHECK(gba_load_rom(gba, max, ROM_MAX));
    free(max);
    CHECK(read_at(gba, 0x09ffffff, 1) == 0xb7);
    CHECK(read_at(gba, 0x0bffffff, 1) == 0xb7);
    CHECK(read_at(gba, 0x0dffffff, 1) == 0xb7);
}

static void video_memory(Gba *gba)
{
    const uint32_t stores[] = {0xe5c10001, 0xe5c20001}; /* STRB r0,[r1/r2,#1] */
    program(gba, stores, 2);
    CHECK(bus_write(gba, 0x04000000, 2, 0x403));
    gba->cpu.r[0] = 0x3412;
    gba->cpu.r[1] = 0x05000000;
    gba->cpu.r[2] = 0x06000000;
    CHECK(cpu_step(gba) && cpu_step(gba));
    CHECK(read_at(gba, 0x05000000, 2) == 0x1212);
    CHECK(read_at(gba, 0x06000000, 2) == 0x1212);

    CHECK(bus_write(gba, 0x06010000, 4, 0x12345678));
    CHECK(bus_write(gba, 0x06014000, 4, 0x87654321));
    for (unsigned mode = 3; mode <= 5; ++mode) {
        CHECK(bus_write(gba, 0x04000000, 2, mode));
        for (unsigned width = 1; width <= 4; width *= 2) {
            CHECK(read_at(gba, 0x06018000, width) == 0);
            CHECK(bus_write(gba, 0x06018000, width, 0xffffffff));
            CHECK(read_at(gba, 0x06038000, width) == 0);
            CHECK(read_at(gba, 0x06010000, 4) == 0x12345678);
        }
        CHECK(read_at(gba, 0x0601c000, 4) == 0x87654321);
    }
    CHECK(bus_write(gba, 0x0601c000, 2, 0xabcd));
    CHECK(read_at(gba, 0x06014000, 4) == 0x8765abcd);
    CHECK(bus_write(gba, 0x04000000, 2, 0));
    CHECK(read_at(gba, 0x06018000, 4) == 0x12345678);
    CHECK(bus_write(gba, 0x06018000, 4, 0xaabbccdd));
    CHECK(read_at(gba, 0x06010000, 4) == 0xaabbccdd);
}

static void video_fetch(Gba *gba)
{
    const uint32_t bx[] = {0xe12fff10}; /* BX r0 */
    static const struct { uint32_t base, mirror; } regions[] = {
        {0x06014000, 0x0601c000}, {0x05000000, 0x05000400}, {0x07000000, 0x07000400}
    };
    for (size_t i = 0; i < sizeof(regions) / sizeof(*regions); ++i) {
        program(gba, bx, 1);
        CHECK(bus_write(gba, 0x04000000, 2, 0x403));
        CHECK(bus_write(gba, regions[i].base, 2, 0x212a)); /* MOVS r1,#42 */
        gba->cpu.r[0] = regions[i].mirror | 1;
        CHECK(cpu_step(gba) && gba->cpu.r[15] == regions[i].mirror);
        CHECK(cpu_step(gba) && gba->cpu.r[1] == 42);
    }
    uint32_t opcode;
    CHECK(bus_fetch(gba, 0x06018000, 2, &opcode) && opcode == 0);
    CHECK(!bus_fetch(gba, 0x06000001, 2, &opcode));
}

static void hardware(Gba *gba)
{
    gba_reset(gba);
    static const struct { uint32_t base, mirror; } mirrors[] = {
        {0x02000000, 0x02040000}, {0x03000000, 0x03008000},
        {0x05000000, 0x05000400}, {0x06010000, 0x06018000},
        {0x06000000, 0x06020000}, {0x07000000, 0x07000400},
    };
    for (size_t i = 0; i < sizeof(mirrors) / sizeof(*mirrors); ++i) {
        CHECK(bus_write(gba, mirrors[i].mirror, 4, 0x12345678));
        CHECK(read_at(gba, mirrors[i].base, 4) == 0x12345678);
        CHECK(read_at(gba, mirrors[i].base + 1, 1) == 0x56);
        CHECK(read_at(gba, mirrors[i].base + 2, 2) == 0x1234);
    }
    CHECK(bus_write(gba, 0x05000001, 1, 0x12));
    CHECK(read_at(gba, 0x05000000, 2) == 0x1212);
    CHECK(bus_write(gba, 0x07000001, 1, 0xff));
    CHECK(read_at(gba, 0x07000000, 4) == 0x12345678);
    CHECK(bus_write(gba, 0x04000000, 2, 0x403));
    CHECK(bus_write(gba, 0x06000001, 1, 0x1f));
    CHECK(read_at(gba, 0x06000000, 2) == 0x1f1f);
    CHECK(bus_write(gba, 0x06014001, 1, 0xff));
    CHECK(read_at(gba, 0x06014000, 2) == 0);
    CHECK(bus_write(gba, 0x04000004, 4, 0xffff013f));
    CHECK(read_at(gba, 0x04000004, 4) == 0x0138);

    for (unsigned i = 0; i < FRAME_LINES * LINE_CYCLES; ++i) {
        unsigned line = i / LINE_CYCLES, cycle = i % LINE_CYCLES;
        unsigned flags = (line >= 160 && line < 227 ? 1 : 0) |
                         (cycle >= HBLANK_START ? 2 : 0) | (line == 1 ? 4 : 0);
        CHECK(read_at(gba, 0x04000004, 2) == (0x0138 | flags));
        CHECK(read_at(gba, 0x04000006, 2) == line);
        CHECK(display_tick(gba) == (i + 1 == FRAME_LINES * LINE_CYCLES));
    }
    CHECK(gba->line == 0 && gba->cycle == 0);
    CHECK(gba_framebuffer(gba)[0] == 0xffffc639);
    CHECK(read_at(gba, 0x04000130, 2) == 0x3ff);
    gba_set_buttons(gba, GBA_A | GBA_START | GBA_L);
    CHECK(bus_write(gba, 0x04000130, 2, 0));
    CHECK(read_at(gba, 0x04000130, 2) == 0x1f6);
    CHECK(read_at(gba, 0x04000130, 1) == 0xf6);
    CHECK(read_at(gba, 0x04000131, 1) == 1);
    CHECK(read_at(gba, 0x04000130, 2) == 0x1f6);
    gba_set_buttons(gba, 0);
    CHECK(read_at(gba, 0x04000130, 2) == 0x3ff);
}

static uint32_t pixel(const Gba *gba, unsigned x, unsigned y)
{
    return gba_framebuffer(gba)[y * GBA_WIDTH + x];
}

static void integration(Gba *gba, const char *path)
{
    CHECK(gba_load_file(gba, path));
    CHECK(gba_run_frame(gba)); /* Initial visible scanlines precede the first input sample. */
    CHECK(pixel(gba, 16, 32) == 0xff0000ff && pixel(gba, 40, 32) == 0xffff0000);
    gba_set_buttons(gba, GBA_RIGHT);
    for (unsigned frame = 1; frame <= 6; ++frame) {
        CHECK(gba_run_frame(gba));
        unsigned x = 16 + 4 * (frame - 1);
        CHECK(pixel(gba, x, 32) == 0xff0000ff);
        CHECK(pixel(gba, x - 1, 32) == 0xff000000);
    }
    gba_set_buttons(gba, 0);
    CHECK(gba_run_frame(gba));
    CHECK(pixel(gba, 40, 32) == 0xff00ff00);
    CHECK(pixel(gba, 36, 32) == 0xff000000);
    CHECK(gba_run_frame(gba) && pixel(gba, 40, 32) == 0xff00ff00);
    gba_set_buttons(gba, GBA_START);
    CHECK(gba_run_frame(gba) && pixel(gba, 40, 32) == 0xff00ff00);
    gba_set_buttons(gba, 0);
    CHECK(gba_run_frame(gba));
    CHECK(pixel(gba, 16, 32) == 0xff0000ff && pixel(gba, 40, 32) == 0xffff0000);
    CHECK(pixel(gba, 24, 32) == 0xff000000);
    CHECK(gba_run_frame(gba) && pixel(gba, 16, 32) == 0xff0000ff);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    Gba *gba = gba_create();
    CHECK(gba);
    regressions(gba);
    instructions(gba);
    faults_and_cartridge(gba);
    video_memory(gba);
    video_fetch(gba);
    hardware(gba);
    integration(gba, argv[1]);
    gba_destroy(gba);
    puts("Core and cartridge tests passed");
    return EXIT_SUCCESS;
}
