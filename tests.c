#define _POSIX_C_SOURCE 200809L
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
    CHECK(bus_write(gba, ROM_BASE, 4, 0));
    CHECK(read_at(gba, ROM_BASE, 4) == ram[0]);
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
    const uint32_t swi[] = {0xeffe0000};
    program(gba, swi, 1);
    CHECK(!gba_run_frame(gba));
    const GbaFault *fault = gba_fault(gba);
    CHECK(fault->kind == GBA_FAULT_SWI && fault->address == ROM_BASE);
    CHECK(fault->has_opcode && fault->opcode == swi[0] && !fault->thumb);
    CHECK(!gba_run_frame(gba) && fault->address == ROM_BASE);

    const uint32_t conditional[] = {0x0ffe0000, 0xe12fff10, 0x0000dffe};
    program(gba, conditional, 3);
    gba->cpu.r[0] = ROM_BASE + 9;
    CHECK(!gba_run_frame(gba));
    CHECK(fault->kind == GBA_FAULT_SWI && fault->thumb && fault->has_opcode);
    CHECK(fault->address == ROM_BASE + 8 && fault->opcode == 0xdffe);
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

static void write_at(Gba *gba, uint32_t address, unsigned width, uint32_t value)
{
    CHECK(bus_write(gba, address, width, value));
}

static void cpu_families(Gba *gba)
{
    const uint32_t code[] = {
        0xe0020190, /* MUL r2,r0,r1 */
        0xe0854190, /* UMULL r4,r5,r0,r1 */
        0xe8a60037, /* STMIA r6!,{r0-r2,r4,r5} */
        0xe9360380, /* LDMDB r6!,{r7-r9} */
        0xe106a090, /* SWP r10,r0,[r6] */
        0xe321f012, /* MSR CPSR_c,#0x12 */
        0xe10fb000, /* MRS r11,CPSR */
        0xe321f01f, /* MSR CPSR_c,#0x1f */
        0xe12fff1c, /* BX r12 */
        0xbc0cb403, /* PUSH {r0,r1}; POP {r2,r3} */
        0xcf30c70c  /* STMIA r7!,{r2,r3}; LDMIA r7!,{r4,r5} */
    };
    program(gba, code, sizeof(code) / sizeof(*code));
    gba->cpu.r[0] = UINT32_MAX;
    gba->cpu.r[1] = 2;
    gba->cpu.r[6] = 0x02000000;
    gba->cpu.r[12] = ROM_BASE + 37;
    for (unsigned i = 0; i < 5; ++i)
        CHECK(cpu_step(gba));
    CHECK(gba->cpu.r[2] == 0xfffffffe && gba->cpu.r[4] == 0xfffffffe && gba->cpu.r[5] == 1);
    CHECK(gba->cpu.r[7] == 0xfffffffe && gba->cpu.r[8] == 0xfffffffe && gba->cpu.r[9] == 1);
    CHECK(gba->cpu.r[10] == 0xfffffffe && read_at(gba, 0x02000008, 4) == UINT32_MAX);
    CHECK(cpu_step(gba) && gba->cpu.r[13] == 0x03007fa0);
    CHECK(cpu_step(gba) && gba->cpu.r[11] == 0x12);
    CHECK(cpu_step(gba) && gba->cpu.r[13] == 0x03007f00);
    CHECK(cpu_step(gba) && (gba->cpu.cpsr & 32));
    gba->cpu.r[7] = 0x02000100;
    CHECK(cpu_step(gba) && gba->cpu.r[13] == 0x03007ef8);
    CHECK(cpu_step(gba) && gba->cpu.r[2] == UINT32_MAX && gba->cpu.r[3] == 2);
    CHECK(cpu_step(gba) && read_at(gba, 0x02000104, 4) == 2);
    write_at(gba, 0x02000108, 4, 17);
    write_at(gba, 0x0200010c, 4, 29);
    CHECK(cpu_step(gba) && gba->cpu.r[4] == 17 && gba->cpu.r[5] == 29);
}

static void fiq_writeback_fixture(Gba *gba)
{
    const uint32_t code[] = {0xe8f88001}; /* LDMIA r8!,{r0,pc}^ */
    program(gba, code, 1);
    gba->cpu.r[8] = 0x76543210;
    cpu_exception(&gba->cpu, 0x11, ROM_BASE, ROM_BASE + 4);
    gba->cpu.r[8] = 0x02000000;
    write_at(gba, 0x02000000, 4, 42);
    write_at(gba, 0x02000004, 4, ROM_BASE + 4);
    CHECK(cpu_step(gba) && gba->cpu.cpsr == 0x1f && gba->cpu.r[15] == ROM_BASE + 4);
    CHECK(gba->cpu.r[0] == 42 && gba->cpu.r[8] == 0x76543210);
    cpu_exception(&gba->cpu, 0x11, 0x1c, ROM_BASE + 8);
    CHECK(gba->cpu.r[8] == 0x02000008);
}

static void hle_fixture(Gba *gba)
{
    const uint32_t code[] = {0xef090000, 0xef0a0000, 0xe5912000, 0xe3a00001, 0x12345678};
    program(gba, code, sizeof(code) / sizeof(*code));
    gba->cpu.r[0] = 0x4000;
    CHECK(cpu_step(gba) && gba->cpu.r[0] == 0x2000 && gba->cpu.r[1] == 0xffffc000);
    gba->cpu.r[0] = 0;
    gba->cpu.r[1] = UINT32_MAX;
    CHECK(cpu_step(gba) && gba->cpu.r[0] == 0xc000);
    gba->cpu.r[1] = 0x10000000;
    CHECK(cpu_step(gba) && gba->cpu.r[2] == 0x12345678);
    CHECK(read_at(gba, 0x04000010, 2) == 0x5678);
    CHECK(read_at(gba, 0x04000012, 2) == 0x1234);
    write_at(gba, 0x04000008, 2, 0xffff);
    CHECK(read_at(gba, 0x04000008, 2) == 0xdfff);
    write_at(gba, 0x040000b8, 2, 0xffff);
    CHECK(read_at(gba, 0x040000b8, 2) == 0);
    write_at(gba, 0x04000800, 4, 0x0e000020);
    CHECK(bus_cycles(gba, 0x02000000, 4, false) == 4);
    CHECK(read_at(gba, 0x04010800, 4) == 0x0e000020);

    const uint32_t irq_program[] = {0xeafffffe};
    program(gba, irq_program, 1);
    write_at(gba, 0x03000000, 4, 0xe1c020b0); /* STRH r2,[r0] */
    write_at(gba, 0x03000004, 4, 0xe12fff1e); /* BX lr */
    write_at(gba, 0x03007ffc, 4, 0x03000000);
    write_at(gba, 0x04000200, 2, 1);
    write_at(gba, 0x04000208, 2, 1);
    gba->cpu.r[2] = 7;
    irq_raise(gba, 1);
    scheduler_step(gba);
    CHECK(!gba->hle_irq);
    scheduler_step(gba);
    CHECK(gba->hle_irq && gba->cpu.r[13] == 0x03007f88);
    CHECK(read_at(gba, 0x03007f90, 4) == 7);
    write_at(gba, 0x04000202, 2, 1);
    for (unsigned i = 0; i < 3; ++i)
        scheduler_step(gba);
    CHECK(!gba->hle_irq && gba->cpu.r[2] == 7 && gba->cpu.r[15] == ROM_BASE);
    CHECK(gba->cpu.r[13] == 0x03007f00);
}

static void register_reset_fixture(Gba *gba)
{
    const uint32_t code[] = {0xef010000}; /* RegisterRamReset */
    program(gba, code, 1);
    write_at(gba, 0x04000000, 2, 0x1f04);
    write_at(gba, 0x02000000, 4, 0x12345678);
    CHECK(cpu_step(gba));
    CHECK(read_at(gba, 0x04000000, 2) == 0x0080);
    CHECK(read_at(gba, 0x02000000, 4) == 0x12345678);
}

static void synthetic_bios(void)
{
    Gba *gba = gba_create();
    CHECK(gba);
    char path[] = "/tmp/gba469-bios-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    FILE *file = fdopen(fd, "wb");
    CHECK(file);
    uint32_t vectors[] = {
        0xe59ff018, /* Reset loads the ROM entry from 0x20. */
        0xe1b0f00e, /* Undefined returns to the following instruction. */
        0xe1b0f00e, /* SWI returns to ARM or Thumb. */
        0xe25ef004, /* Prefetch abort return. */
        0xe25ef008, /* Data abort return. */
        0,
        0xe25ef004, /* IRQ return. */
        0xe25ef004,
        ROM_BASE
    };
    uint8_t bios[0x4000] = {0};
    for (unsigned i = 0; i < sizeof(vectors) / sizeof(*vectors); ++i)
        for (unsigned j = 0; j < 4; ++j)
            bios[i * 4 + j] = (uint8_t)(vectors[i] >> (8 * j));
    CHECK(fwrite(bios, 1, sizeof(bios), file) == sizeof(bios));
    CHECK(fclose(file) == 0);
    CHECK(gba_load_bios(gba, path));
    file = fopen(path, "ab");
    CHECK(file && fputc(0, file) == 0 && fclose(file) == 0);
    CHECK(!gba_load_bios(gba, path));
    CHECK(unlink(path) == 0);
    const uint32_t code[] = {0xe321f01f, 0xef060000, 0xe12fff10, 0x212adf08};
    program(gba, code, sizeof(code) / sizeof(*code));
    CHECK(gba->cpu.r[15] == 0 && gba->cpu.cpsr == 0xd3);
    CHECK(read_at(gba, 0x20, 4) == ROM_BASE);
    CHECK(cpu_step(gba) && gba->cpu.r[15] == ROM_BASE);
    CHECK(cpu_step(gba) && gba->cpu.cpsr == 0x1f);
    CHECK(read_at(gba, 0x20, 4) == gba->bios_latch);
    CHECK(cpu_step(gba) && gba->cpu.r[15] == 8 && gba->cpu.r[14] == ROM_BASE + 8);
    CHECK(gba->cpu.spsr[3] == 0x1f);
    CHECK(cpu_step(gba) && gba->cpu.r[15] == ROM_BASE + 8 && gba->cpu.cpsr == 0x1f);
    gba->cpu.r[0] = ROM_BASE + 13;
    CHECK(cpu_step(gba) && cpu_step(gba) && gba->cpu.r[15] == 8);
    CHECK(cpu_step(gba) && gba->cpu.cpsr == 0x3f);
    write_at(gba, 0x04000200, 2, 1);
    write_at(gba, 0x04000208, 2, 1);
    irq_raise(gba, 1);
    gba->wait_irq = 1;
    for (unsigned i = 0; i < 4; ++i) {
        scheduler_step(gba);
        CHECK(gba->cpu.r[15] == ROM_BASE + 14);
    }
    scheduler_step(gba);
    gba->wait_irq = 0;
    CHECK(gba->cpu.r[15] == 0x18 && gba->cpu.r[14] == ROM_BASE + 18);
    CHECK(gba->cpu.spsr[2] == 0x3f && (gba->cpu.cpsr & 31) == 0x12);
    write_at(gba, 0x04000202, 2, 1);
    scheduler_step(gba);
    CHECK(gba->cpu.r[15] == ROM_BASE + 14 && gba->cpu.cpsr == 0x3f);
    CHECK(cpu_step(gba) && gba->cpu.r[1] == 42);
    gba->cpu.r[15] = 0x10000000;
    CHECK(cpu_step(gba) && gba->cpu.r[15] == 0x0c);
    CHECK((gba->cpu.cpsr & 31) == 0x17 && gba->cpu.r[14] == 0x10000004);
    CHECK(cpu_step(gba) && gba->cpu.r[15] == 0x10000000 && gba->cpu.cpsr == 0x3f);
    cpu_exception(&gba->cpu, 0x11, 0x1c, ROM_BASE + 18);
    CHECK((gba->cpu.cpsr & 0xff) == 0xd1 && gba->cpu.spsr[1] == 0x3f);
    CHECK(cpu_step(gba) && gba->cpu.r[15] == ROM_BASE + 14 && gba->cpu.cpsr == 0x3f);
    gba_destroy(gba);
}

static void timer_bus_fixture(Gba *gba)
{
    gba_reset(gba);
    gba->halted = true;
    for (unsigned i = 0; i < 11; ++i)
        scheduler_step(gba);
    write_at(gba, 0x04000100, 4, 0x00811234);
    while (gba->cycles < 63)
        scheduler_step(gba);
    CHECK(read_at(gba, 0x04000100, 2) == 0x1234);
    scheduler_step(gba);
    CHECK(read_at(gba, 0x04000100, 2) == 0x1235);
    write_at(gba, 0x04000102, 2, 0);
    write_at(gba, 0x04000100, 2, 0x5678);
    CHECK(read_at(gba, 0x04000100, 2) == 0x1235);
    write_at(gba, 0x04000102, 2, 0x80);
    CHECK(read_at(gba, 0x04000100, 2) == 0x5678);
    write_at(gba, 0x03000000, 2, 0x8808); /* LDRH r0,[r1] */
    gba->cpu.r[1] = 0x04000100;
    gba->cpu.r[15] = 0x03000000;
    gba->cpu.cpsr |= 32;
    gba->halted = false;
    scheduler_step(gba);
    CHECK(gba->cpu.r[0] == 0x5678);
    CHECK(gba->cycles == 67 && read_at(gba, 0x04000100, 2) == 0x567a);
}

static void display_bus_fixture(Gba *gba)
{
    gba_reset(gba);
    write_at(gba, 0x03000000, 2, 0x8808); /* LDRH r0,[r1] */
    gba->cpu.r[1] = 0x04000004;
    gba->cpu.r[15] = 0x03000000;
    gba->cpu.cpsr |= 32;
    gba->cycle = HBLANK_START - 2;
    scheduler_step(gba);
    CHECK(!(gba->cpu.r[0] & 2) && (read_at(gba, 0x04000004, 2) & 2));

    gba_reset(gba);
    gba->cycle = HBLANK_START - 3;
    write_at(gba, 0x040000bc, 4, 0x04000004);
    write_at(gba, 0x040000c0, 4, 0x03000000);
    write_at(gba, 0x040000c4, 4, 0x80000001);
    scheduler_step(gba);
    CHECK(!(read_at(gba, 0x03000000, 2) & 2) && (read_at(gba, 0x04000004, 2) & 2));
}

static void vcount_irq_fixture(Gba *gba)
{
    gba_reset(gba);
    gba->halted = true;
    for (unsigned i = 0; i < LINE_CYCLES; ++i)
        scheduler_step(gba);
    CHECK(read_at(gba, 0x04000006, 2) == 1);
    write_at(gba, 0x04000200, 2, 4);
    write_at(gba, 0x04000004, 2, 0x0120);
    CHECK((read_at(gba, 0x04000004, 2) & 4) && read_at(gba, 0x04000202, 2) == 4);
    CHECK(gba->irq_due > gba->cycles);
    write_at(gba, 0x04000202, 2, 4);
    write_at(gba, 0x04000005, 1, 1);
    CHECK(read_at(gba, 0x04000202, 2) == 0);
    write_at(gba, 0x04000004, 2, 0x0100);
    write_at(gba, 0x04000004, 1, 0x20);
    CHECK(read_at(gba, 0x04000202, 2) == 0);
    write_at(gba, 0x04000005, 1, 2);
    CHECK(!(read_at(gba, 0x04000004, 2) & 4));
    for (unsigned i = 0; i < LINE_CYCLES; ++i)
        scheduler_step(gba);
    CHECK(read_at(gba, 0x04000006, 2) == 2);
    CHECK((read_at(gba, 0x04000004, 2) & 4) && read_at(gba, 0x04000202, 2) == 4);
}

static void scheduler_fixture(Gba *gba)
{
    const uint32_t loop[] = {0xeafffffe};
    program(gba, loop, 1);
    CHECK(bus_cycles(gba, ROM_BASE, 4, false) == 8);
    CHECK(bus_cycles(gba, ROM_BASE + 4, 4, true) == 6);
    write_at(gba, 0x04000204, 2, 0x10);
    CHECK(bus_cycles(gba, ROM_BASE + 4, 4, true) == 4);
    write_at(gba, 0x04000100, 4, 0x0080fffe);
    write_at(gba, 0x04000104, 4, 0x00c4ffff);
    write_at(gba, 0x04000200, 2, 0x10);
    write_at(gba, 0x04000301, 1, 0);
    scheduler_step(gba);
    CHECK(gba->cycles == 1 && !(read_at(gba, 0x04000202, 2) & 0x10));
    scheduler_step(gba);
    CHECK(gba->cycles == 2 && !(read_at(gba, 0x04000202, 2) & 0x10));
    CHECK(read_at(gba, 0x04000100, 2) == 0xffff);
    scheduler_step(gba);
    CHECK(gba->cycles == 3 && (read_at(gba, 0x04000202, 2) & 0x10));
    scheduler_step(gba);
    CHECK(!gba->halted && gba->cycles > 3);
    write_at(gba, 0x04000202, 2, 0x10);
    CHECK(!(read_at(gba, 0x04000202, 2) & 0x10));

    write_at(gba, 0x02000000, 4, 0x04030201);
    write_at(gba, 0x02000004, 4, 0x08070605);
    for (unsigned i = 0; i < 2; ++i) {
        write_at(gba, 0x040000b0 + 12 * i, 4, 0x02000000 + 4 * i);
        write_at(gba, 0x040000b4 + 12 * i, 4, 0x03000000);
        write_at(gba, 0x040000b8 + 12 * i, 4, 0xe6600001);
    }
    gba->cycle = HBLANK_START - 1;
    display_tick(gba);
    uint64_t start = gba->cycles;
    scheduler_step(gba);
    CHECK(gba->cycles - start == 9);
    CHECK(read_at(gba, 0x03000000, 4) == 0x04030201 && gba->dma[1].pending);
    scheduler_step(gba);
    CHECK(read_at(gba, 0x03000000, 4) == 0x08070605);
    CHECK((read_at(gba, 0x04000202, 2) & 0x300) == 0x300);
    CHECK(gba->dma[0].dst == 0x03000000 && (gba->io[0xbb] & 128));
    dma_request(gba, 2);
    CHECK(gba->dma[0].pending && gba->dma[1].pending);

    const uint32_t prefetch[] = {0xe5910000, 0xe1a00000}; /* LDR; NOP */
    program(gba, prefetch, 2);
    gba->cpu.r[1] = 0x02000000;
    write_at(gba, 0x04000204, 2, 0x4010);
    CHECK(cpu_step(gba) && gba->prefetch_cycles >= 4);
    CHECK(cpu_step(gba) && gba->step_cycles == 1);
}

static void capture_fixture(Gba *gba)
{
    gba_reset(gba);
    write_at(gba, 0x02000000, 4, 0x22221111);
    write_at(gba, 0x02000004, 4, 0x44443333);
    write_at(gba, 0x040000d4, 4, 0x02000000);
    write_at(gba, 0x040000d8, 4, 0x06000000);
    write_at(gba, 0x040000dc, 4, 0xf2600001);
    gba->line = 1;
    gba->cycle = HBLANK_START - 1;
    display_tick(gba);
    CHECK(!gba->dma[3].pending);
    gba->line = 2;
    gba->cycle = HBLANK_START - 1;
    display_tick(gba);
    CHECK(gba->dma[3].pending);
    scheduler_step(gba);
    CHECK(read_at(gba, 0x06000000, 2) == 0x1111);
    CHECK((read_at(gba, 0x040000de, 2) & 0x8000) && (read_at(gba, 0x04000202, 2) & 0x800));
    write_at(gba, 0x04000202, 2, 0x800);
    gba->line = 161;
    gba->cycle = HBLANK_START - 1;
    display_tick(gba);
    scheduler_step(gba);
    CHECK(read_at(gba, 0x06000000, 2) == 0x2222);
    CHECK(!(read_at(gba, 0x040000de, 2) & 0x8000) && (read_at(gba, 0x04000202, 2) & 0x800));
    gba->line = 162;
    gba->cycle = HBLANK_START - 1;
    display_tick(gba);
    CHECK(!gba->dma[3].pending);
    write_at(gba, 0x040000dc, 4, 0xb0000001);
    gba->line = 3;
    gba->cycle = HBLANK_START - 1;
    display_tick(gba);
    scheduler_step(gba);
    CHECK(read_at(gba, 0x06000000, 2) == 0x1111 && !(gba->io[0xdf] & 128));
}

static void video_fixture(Gba *gba)
{
    gba_reset(gba);
    write_at(gba, 0x05000002, 2, 31);
    write_at(gba, 0x05000004, 2, 31 << 5);
    write_at(gba, 0x05000202, 2, 31 << 10);
    write_at(gba, 0x06000000, 2, 0x1111);
    write_at(gba, 0x06010000, 2, 0x1111);
    write_at(gba, 0x04000008, 2, 0x100);
    write_at(gba, 0x04000000, 2, 0x100);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xffff0000);
    for (unsigned i = 1; i < 128; ++i)
        write_at(gba, 0x07000000 + 8 * i, 2, 0x200);
    write_at(gba, 0x04000000, 2, 0x1100);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xff0000ff);
    write_at(gba, 0x07000000, 2, 0x100);
    write_at(gba, 0x07000006, 2, 0x100);
    write_at(gba, 0x0700001e, 2, 0x100);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xff0000ff);
    write_at(gba, 0x07000006, 2, 0x200);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xffff0000);
    CHECK(pixel(gba, 2, 0) == 0xff0000ff);
    write_at(gba, 0x07000000, 2, 0x400);
    write_at(gba, 0x04000050, 2, 0x100);
    write_at(gba, 0x04000052, 2, 0x0808);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xff7b007b);
    write_at(gba, 0x04000050, 2, 0x0090);
    write_at(gba, 0x04000054, 2, 8);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xff7b7bff);
    write_at(gba, 0x04000050, 2, 0x0190);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xff7b007b);
    write_at(gba, 0x04000050, 2, 0);
    write_at(gba, 0x07000000, 2, 0x800);
    write_at(gba, 0x04000000, 2, 0x9100);
    write_at(gba, 0x0400004a, 2, 0x0100);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xffff0000 && pixel(gba, 4, 0) == 0xff000000);
    write_at(gba, 0x04000000, 2, 0x100);
    write_at(gba, 0x04000008, 2, 0x140);
    write_at(gba, 0x0400004c, 2, 7);
    write_at(gba, 0x04000050, 2, 0x81);
    write_at(gba, 0x04000054, 2, 8);
    video_scanline(gba);
    CHECK(pixel(gba, 7, 0) == 0xffff7b7b);
    write_at(gba, 0x04000050, 2, 0);
    write_at(gba, 0x0400000c, 2, 0x100);
    for (unsigned mode = 1; mode <= 5; ++mode) {
        write_at(gba, 0x04000000, 2, 0x400 | mode | (mode >= 4 ? 0x10 : 0));
        if (mode <= 2)
            write_at(gba, 0x06000000, 2, 0x0202);
        else if (mode == 3)
            write_at(gba, 0x06000000, 2, 31 << 5);
        else if (mode == 4)
            write_at(gba, 0x0600a000, 2, 0x0202);
        else
            write_at(gba, 0x0600a000, 2, 31 << 5);
        video_scanline(gba);
        CHECK(pixel(gba, 0, 0) == 0xff00ff00);
    }
    write_at(gba, 0x04000000, 2, 0x1404);
    write_at(gba, 0x07000000, 2, 0);
    write_at(gba, 0x07000004, 2, 0x0600); /* Bitmap OBJ tile 512, priority 1 */
    write_at(gba, 0x06014000, 2, 0x1111);
    write_at(gba, 0x06000000, 2, 0x0200);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 0) == 0xff0000ff && pixel(gba, 1, 0) == 0xff00ff00);
    write_at(gba, 0x04000000, 2, 0x0415);
    gba->line = 7;
    write_at(gba, 0x04000028, 4, 0x100);
    write_at(gba, 0x0400002c, 4, 0);
    write_at(gba, 0x0600a002, 2, 31);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 7) == 0xffff0000);
    ++gba->line;
    video_line_start(gba);
    write_at(gba, 0x0600a000 + 322, 2, 31 << 10);
    video_scanline(gba);
    CHECK(pixel(gba, 0, 8) == 0xff0000ff);
}

static void audio_bias_fixture(Gba *gba)
{
    gba_reset(gba);
    gba->halted = true;
    write_at(gba, 0x04000084, 1, 128);
    write_at(gba, 0x040000a0, 4, 0x40404040);
    write_at(gba, 0x04000100, 4, 0x0080fe01);
    const unsigned biases[] = {0, 1023, 512};
    int16_t stereo[2];
    for (unsigned j = 0; j < sizeof(biases) / sizeof(*biases); ++j) {
        write_at(gba, 0x04000088, 2, biases[j]);
        for (unsigned i = 0; i < 512; ++i)
            scheduler_step(gba);
        CHECK(gba_read_audio(gba, stereo, 1) == 1 && stereo[0] == 0 && stereo[1] == 0);
    }
    write_at(gba, 0x04000082, 2, 0x0204);
    write_at(gba, 0x04000088, 2, 1020);
    for (unsigned i = 0; i < 512; ++i)
        scheduler_step(gba);
    CHECK(gba_read_audio(gba, stereo, 1) == 1 && stereo[0] == 3 * 32768 / 1020 && stereo[1] == 0);

    gba_reset(gba);
    gba->halted = true;
    write_at(gba, 0x04000084, 1, 128);
    write_at(gba, 0x04000088, 2, 0);
    write_at(gba, 0x04000082, 2, 0x222c); /* Both full-volume FIFOs routed left. */
    write_at(gba, 0x040000a0, 4, 0x50505050);
    write_at(gba, 0x040000a4, 4, 0x70707050);
    write_at(gba, 0x04000100, 4, 0x0080fe01);
    for (unsigned i = 0; i < 512; ++i)
        scheduler_step(gba);
    CHECK(gba_read_audio(gba, stereo, 1) == 1 && stereo[0] == 640 * 32768 / 1023 && stereo[1] == 0);
    for (unsigned i = 0; i < 512; ++i)
        scheduler_step(gba);
    CHECK(gba_read_audio(gba, stereo, 1) == 1 && stereo[0] == 768 * 32768 / 1023 && stereo[1] == 0);
}

static void audio_fixture(Gba *gba)
{
    gba_reset(gba);
    write_at(gba, 0x04000084, 1, 128);
    write_at(gba, 0x04000082, 2, 0x0200);
    write_at(gba, 0x040000a0, 4, 0x40404040);
    write_at(gba, 0x04000100, 4, 0x0080fe01);
    gba->halted = true;
    for (unsigned i = 0; i < 512; ++i)
        scheduler_step(gba);
    int16_t stereo[4];
    CHECK(gba_read_audio(gba, stereo, 2) == 1);
    CHECK(stereo[0] == 8192 && stereo[1] == 0 && gba->audio.fifo[0].count == 3);
    write_at(gba, 0x04000082, 2, 0x0204);
    for (unsigned i = 0; i < 512; ++i)
        scheduler_step(gba);
    CHECK(gba_read_audio(gba, stereo, 2) == 1 && stereo[0] == 16384 && stereo[1] == 0);
    write_at(gba, 0x04000082, 2, 0);
    write_at(gba, 0x04000080, 2, 0x1177);
    write_at(gba, 0x04000062, 2, 0xf080);
    write_at(gba, 0x04000064, 2, 0x8700);
    for (unsigned i = 0; i < 512; ++i)
        scheduler_step(gba);
    CHECK(gba_read_audio(gba, stereo, 2) == 1 && stereo[0] != 0 && stereo[0] == stereo[1]);

    for (unsigned i = 0; i < 4; ++i)
        write_at(gba, 0x02000000 + i * 4, 4, 0x10101010 + i);
    write_at(gba, 0x040000bc, 4, 0x02000000);
    write_at(gba, 0x040000c0, 4, 0x040000a0);
    write_at(gba, 0x040000c4, 4, 0xb2000001);
    audio_timer(gba, 0);
    CHECK(gba->dma[1].pending);
    for (unsigned i = 0; i < 4; ++i)
        scheduler_step(gba);
    CHECK(!gba->dma[1].pending && (gba->io[0xc7] & 128));
    CHECK(gba->audio.fifo[0].count == 16 && gba->dma[1].src == 0x02000010);
}

static void flash_unlock(Gba *gba, unsigned command)
{
    write_at(gba, 0x0e005555, 1, 0xaa);
    write_at(gba, 0x0e002aaa, 1, 0x55);
    write_at(gba, 0x0e005555, 1, command);
}

static void save_fixture(void)
{
    Gba *gba = gba_create();
    CHECK(gba);
    uint8_t rom[192] = "FLASH1M_V";
    CHECK(gba_load_rom(gba, rom, sizeof(rom)) && gba->save.type == GBA_SAVE_FLASH128);
    flash_unlock(gba, 0x90);
    CHECK(read_at(gba, 0x0e000000, 1) == 0xc2);
    write_at(gba, 0x0e000000, 1, 0xf0);
    flash_unlock(gba, 0xb0);
    write_at(gba, 0x0e000000, 1, 1);
    flash_unlock(gba, 0xa0);
    write_at(gba, 0x0e000000, 1, 0x34);
    char path[] = "/tmp/gba469-save-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0 && close(fd) == 0);
    CHECK(!gba_load_save(gba, path));
    CHECK(read_at(gba, 0x0e000000, 1) == 0x34);
    CHECK(gba_flush_save(gba, path));
    CHECK(gba_load_rom(gba, rom, sizeof(rom)) && gba_load_save(gba, path));
    CHECK(read_at(gba, 0x0e000000, 1) == 0xff);
    flash_unlock(gba, 0xb0);
    write_at(gba, 0x0e000000, 1, 1);
    CHECK(read_at(gba, 0x0e000000, 1) == 0x34 && unlink(path) == 0);

    memcpy(rom, "EEPROM_V", sizeof("EEPROM_V"));
    CHECK(gba_load_rom(gba, rom, sizeof(rom)) && gba->save.type == GBA_SAVE_EEPROM512);
    const uint32_t addr = 0x0d000000;
    write_at(gba, addr, 2, 1);
    write_at(gba, addr, 2, 0);
    for (unsigned i = 0; i < 6; ++i)
        write_at(gba, addr, 2, i == 5);
    for (unsigned i = 0; i < 64; ++i)
        write_at(gba, addr, 2, !(i & 1));
    write_at(gba, addr, 2, 0);
    CHECK(read_at(gba, addr, 2) == 1 && gba->save.bytes[8] == 0xaa);
    write_at(gba, addr, 2, 1);
    write_at(gba, addr, 2, 1);
    for (unsigned i = 0; i < 6; ++i)
        write_at(gba, addr, 2, i == 5);
    write_at(gba, addr, 2, 0);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(read_at(gba, addr, 2) == 0);
    for (unsigned i = 0; i < 64; ++i)
        CHECK(read_at(gba, addr, 2) == !(i & 1));

    memcpy(rom, "SRAM_V", sizeof("SRAM_V"));
    CHECK(gba_load_rom(gba, rom, sizeof(rom)) && gba->save.type == GBA_SAVE_SRAM);
    write_at(gba, 0x0e000100, 1, 0x5a);
    CHECK(read_at(gba, 0x0e008100, 1) == 0x5a);
    gba_destroy(gba);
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
    cpu_families(gba);
    fiq_writeback_fixture(gba);
    hle_fixture(gba);
    register_reset_fixture(gba);
    synthetic_bios();
    timer_bus_fixture(gba);
    display_bus_fixture(gba);
    vcount_irq_fixture(gba);
    scheduler_fixture(gba);
    capture_fixture(gba);
    video_fixture(gba);
    audio_bias_fixture(gba);
    audio_fixture(gba);
    save_fixture();
    integration(gba, argv[1]);
    gba_destroy(gba);
    puts("Core and cartridge tests passed");
    return EXIT_SUCCESS;
}
