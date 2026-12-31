#include <stdbool.h>
#include <inttypes.h>
#include <stdio.h>

#define EWRAM_BASE 0x02000000u
#define ROM_BASE   0x08000000u

typedef struct {
    uint32_t r[16];
    uint32_t fetch_pc;
} ArmCpu;

typedef struct {
    uint8_t *ewram;
    size_t ewram_size;
    const uint8_t *rom;
    size_t rom_size;
} MemoryBus;

static bool try_read_u32_le(const uint8_t *buf, size_t buf_size,
                            size_t offset, uint32_t *out) {
    if (!buf || !out || offset > buf_size || buf_size - offset < 4) {
        fprintf(stderr, "error read buffer at offset %zu\n", offset);
        return false;
    }

    *out = (uint32_t)buf[offset]
         | ((uint32_t)buf[offset + 1] << 8)
         | ((uint32_t)buf[offset + 2] << 16)
         | ((uint32_t)buf[offset + 3] << 24);
    return true;
}

static bool try_write_u32_le(uint8_t *buf, size_t buf_size,
                             size_t offset, uint32_t value) {
    if (!buf || offset > buf_size || buf_size - offset < 4) {
        fprintf(stderr, "error write buffer at offset %zu\n", offset);
        return false;
    }

    buf[offset]     = (uint8_t)(value & 0xFFu);
    buf[offset + 1] = (uint8_t)((value >> 8) & 0xFFu);
    buf[offset + 2] = (uint8_t)((value >> 16) & 0xFFu);
    buf[offset + 3] = (uint8_t)((value >> 24) & 0xFFu);
    return true;
}

static bool bus_read_u32_le(const MemoryBus *bus, uint32_t addr, uint32_t *out) {
    if (!bus || !out) {
        return false;
    }

    if (addr >= ROM_BASE && (uint64_t)addr - ROM_BASE < bus->rom_size) {
        size_t offset = (size_t)(addr - ROM_BASE);
        return try_read_u32_le(bus->rom, bus->rom_size, offset, out);
    }

    if (addr >= EWRAM_BASE && (uint64_t)addr - EWRAM_BASE < bus->ewram_size) {
        size_t offset = (size_t)(addr - EWRAM_BASE);
        return try_read_u32_le(bus->ewram, bus->ewram_size, offset, out);
    }

    fprintf(stderr, "Bus read unmapped address 0x%08" PRIX32 "\n", addr);
    return false;
}

static bool bus_write_u32_le(MemoryBus *bus, uint32_t addr, uint32_t value) {
    if (!bus) {
        return false;
    }

    if (addr >= EWRAM_BASE && (uint64_t)addr - EWRAM_BASE < bus->ewram_size) {
        size_t offset = (size_t)(addr - EWRAM_BASE);
        return try_write_u32_le(bus->ewram, bus->ewram_size, offset, value);
    }

    if (addr >= ROM_BASE && (uint64_t)addr - ROM_BASE < bus->rom_size) {
        fprintf(stderr, "Bus write rejected: ROM is read-only at 0x%08" PRIX32 "\n",
                addr);
        return false;
    }

    fprintf(stderr, "Bus write unmapped address 0x%08" PRIX32 "\n", addr);
    return false;
}

static void cpu_init(ArmCpu *cpu, uint32_t start_pc) {
    for (int i = 0; i < 16; i++) {
        cpu->r[i] = 0;
    }
    cpu->fetch_pc = start_pc;
}

static bool cpu_step(ArmCpu *cpu, MemoryBus *bus) {
    uint32_t pc = cpu->fetch_pc;
    uint32_t instr;

    if (!bus_read_u32_le(bus, pc, &instr)) {
        return false;
    }

    uint32_t next_pc = pc + 4u;
    uint32_t cond = (instr >> 28) & 0xFu;
    uint32_t group = (instr >> 26) & 0x3u;

    if (cond != 0xEu) {
        goto unsupported;
    }

    switch (group) {
    case 0u: {
        // Immediate MOV with no flag update.
        uint32_t immediate = (instr >> 25) & 1u;
        uint32_t opcode = (instr >> 21) & 0xFu;
        uint32_t set_flags = (instr >> 20) & 1u;
        uint32_t rn = (instr >> 16) & 0xFu;
        uint32_t rd = (instr >> 12) & 0xFu;

        if (immediate == 0u || opcode != 0xDu ||
            set_flags != 0u || rn != 0u || rd == 15u) {
            goto unsupported;
        }

        uint32_t rotate = ((instr >> 8) & 0xFu) * 2u;
        uint32_t value = instr & 0xFFu;
        if (rotate != 0u) {
            value = (value >> rotate) | (value << (32u - rotate));
        }

        cpu->r[rd] = value;
        break;
    }

    case 1u: {
        // Word LDR or STR with zero offset and no write-back.
        uint32_t register_offset = (instr >> 25) & 1u;
        uint32_t pre_index = (instr >> 24) & 1u;
        uint32_t add_offset = (instr >> 23) & 1u;
        uint32_t byte_transfer = (instr >> 22) & 1u;
        uint32_t write_back = (instr >> 21) & 1u;
        uint32_t load = (instr >> 20) & 1u;
        uint32_t rn = (instr >> 16) & 0xFu;
        uint32_t rd = (instr >> 12) & 0xFu;
        uint32_t offset = instr & 0xFFFu;

        if (register_offset != 0u || pre_index == 0u ||
            add_offset == 0u || byte_transfer != 0u ||
            write_back != 0u || offset != 0u || rn == 15u || rd == 15u) {
            goto unsupported;
        }

        uint32_t addr = cpu->r[rn];
        if (load != 0u) {
            uint32_t value;
            if (!bus_read_u32_le(bus, addr, &value)) {
                return false;
            }
            cpu->r[rd] = value;
        } else {
            if (!bus_write_u32_le(bus, addr, cpu->r[rd])) {
                return false;
            }
        }

        break;
    }

    case 2u: {
        // ARM B: bits 27–25 are 101, and bit 24 (link) is zero.
        if (((instr >> 24) & 0xFu) != 0xAu) {
            goto unsupported;
        }

        // Sign-extend the encoded 24-bit offset before converting to bytes.
        int32_t word_offset = (int32_t)(instr & 0x00FFFFFFu);
        if ((word_offset & 0x00800000) != 0) {
            word_offset -= 0x01000000;
        }

        int32_t byte_offset = word_offset * 4;
        next_pc = pc + 8u + (uint32_t)byte_offset;
        break;
    }

    default:
        goto unsupported;
    }

    cpu->fetch_pc = next_pc;
    return true;

unsupported:
    fprintf(stderr, "Unsupported instruction 0x%08" PRIX32
                    " at 0x%08" PRIX32 "\n", instr, pc);
    return false;
}

static bool test_branch(void) {
    const uint8_t rom[] = {
        0x01, 0x00, 0x00, 0xEA, // +0x00: B to +0x0C
        0x01, 0x00, 0xA0, 0xE3, // +0x04: MOV R0, #1 (skipped)
        0x02, 0x00, 0xA0, 0xE3, // +0x08: MOV R0, #2 (skipped)
        0x07, 0x00, 0xA0, 0xE3, // +0x0C: MOV R0, #7
        0xFD, 0xFF, 0xFF, 0xEA  // +0x10: B back to +0x0C
    };

    MemoryBus bus = {
        .rom = rom,
        .rom_size = sizeof(rom),
    };

    ArmCpu cpu;
    cpu_init(&cpu, ROM_BASE);

    return cpu_step(&cpu, &bus) &&
           cpu.fetch_pc == ROM_BASE + 0x0Cu &&
           cpu_step(&cpu, &bus) &&
           cpu.r[0] == 7u &&
           cpu.fetch_pc == ROM_BASE + 0x10u &&
           cpu_step(&cpu, &bus) &&
           cpu.fetch_pc == ROM_BASE + 0x0Cu;
}

int main(void) {
    const uint8_t rom[] = {
        0x07, 0x00, 0xA0, 0xE3, // MOV R0, #7
        0x02, 0x14, 0xA0, 0xE3, // MOV R1, #0x02000000
        0x00, 0x00, 0x81, 0xE5, // STR R0, [R1]
        0x00, 0x20, 0x91, 0xE5  // LDR R2, [R1]
    };
    uint8_t ewram[16] = {0};

    MemoryBus bus = {
        .ewram = ewram,
        .ewram_size = sizeof(ewram),
        .rom = rom,
        .rom_size = sizeof(rom),
    };

    uint32_t word;
    if (!bus_read_u32_le(&bus, ROM_BASE + 4u, &word) ||
        word != 0xE3A01402u) {
        fprintf(stderr, "ROM address translation check failed\n");
        return 1;
    }

    // This deliberately triggers the bus's ROM-write diagnostic.
    if (bus_write_u32_le(&bus, ROM_BASE, 0u)) {
        fprintf(stderr, "ROM write protection check failed\n");
        return 1;
    }

    ArmCpu cpu;
    cpu_init(&cpu, ROM_BASE);

    for (size_t i = 0; i < sizeof(rom) / 4u; i++) {
        if (!cpu_step(&cpu, &bus)) {
            return 1;
        }
    }

    if (cpu.r[0] != 7u || cpu.r[1] != EWRAM_BASE ||
        cpu.r[2] != 7u || cpu.fetch_pc != ROM_BASE + 16u ||
        ewram[0] != 0x07u || ewram[1] != 0u ||
        ewram[2] != 0u || ewram[3] != 0u) {
        fprintf(stderr, "ROM-to-EWRAM round trip failed\n");
        return 1;
    }

    printf("Passed: R2=%" PRIu32 ", fetch_pc=0x%08" PRIX32
           ", EWRAM[0..3]=%02X %02X %02X %02X\n",
           cpu.r[2], cpu.fetch_pc,
           (unsigned)ewram[0], (unsigned)ewram[1],
           (unsigned)ewram[2], (unsigned)ewram[3]);

    if (!test_branch()) {
        fprintf(stderr, "ARM branch test failed\n");
        return 1;
    }
    puts("ARM branch test passed");

    return 0;
}
