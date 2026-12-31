#include "internal.h"

#define N (UINT32_C(1) << 31)
#define Z (UINT32_C(1) << 30)
#define C (UINT32_C(1) << 29)
#define V (UINT32_C(1) << 28)
#define T (UINT32_C(1) << 5)

static uint32_t sign_extend(uint32_t value, unsigned bits)
{
    uint32_t sign = 1u << (bits - 1);
    return (value ^ sign) - sign;
}

static uint32_t ror(uint32_t value, unsigned amount)
{
    amount &= 31;
    return amount ? (value >> amount) | (value << (32 - amount)) : value;
}

static uint32_t shift(uint32_t value, unsigned type, unsigned amount,
                      bool immediate, bool *carry)
{
    if (!amount) {
        if (!immediate || type == 0)
            return value;
        if (type == 3) {
            uint32_t result = (value >> 1) | (*carry ? N : 0);
            *carry = value & 1;
            return result;
        }
        amount = 32;
    }
    switch (type) {
    case 0:
        *carry = amount <= 32 && ((value >> (32 - amount)) & 1);
        return amount < 32 ? value << amount : 0;
    case 1:
        *carry = amount <= 32 && ((value >> (amount - 1)) & 1);
        return amount < 32 ? value >> amount : 0;
    case 2: {
        uint32_t fill = value & N ? UINT32_MAX : 0;
        if (amount > 32)
            amount = 32;
        *carry = (value >> (amount - 1)) & 1;
        return amount == 32 ? fill : (value >> amount) | (fill << (32 - amount));
    }
    default:
        value = ror(value, amount);
        *carry = (value & N) != 0;
        return value;
    }
}

static bool condition(const Cpu *cpu, unsigned cond)
{
    bool n = cpu->cpsr & N, z = cpu->cpsr & Z;
    bool c = cpu->cpsr & C, v = cpu->cpsr & V;
    switch (cond) {
    case 0: return z;
    case 1: return !z;
    case 2: return c;
    case 3: return !c;
    case 4: return n;
    case 5: return !n;
    case 6: return v;
    case 7: return !v;
    case 8: return c && !z;
    case 9: return !c || z;
    case 10: return n == v;
    case 11: return n != v;
    case 12: return !z && n == v;
    case 13: return z || n != v;
    default: return cond == 14;
    }
}

static void nz(Cpu *cpu, uint32_t value)
{
    cpu->cpsr = (cpu->cpsr & ~(N | Z)) | (value & N) | (value == 0 ? Z : 0);
}

static uint32_t add(Cpu *cpu, uint32_t a, uint32_t b, bool carry, bool flags)
{
    uint64_t sum = (uint64_t)a + b + carry;
    uint32_t value = (uint32_t)sum;
    if (flags) {
        nz(cpu, value);
        cpu->cpsr = (cpu->cpsr & ~(C | V)) | (sum >> 32 ? C : 0) |
                    ((~(a ^ b) & (a ^ value) & N) ? V : 0);
    }
    return value;
}

static uint32_t alu(Cpu *cpu, unsigned op, uint32_t a, uint32_t b,
                    bool carry, bool flags)
{
    bool old_carry = cpu->cpsr & C;
    uint32_t result;
    switch (op) {
    case 0: case 8: result = a & b; break;
    case 1: case 9: result = a ^ b; break;
    case 2: case 10: return add(cpu, a, ~b, true, flags);
    case 3: return add(cpu, b, ~a, true, flags);
    case 4: case 11: return add(cpu, a, b, false, flags);
    case 5: return add(cpu, a, b, old_carry, flags);
    case 6: return add(cpu, a, ~b, old_carry, flags);
    case 7: return add(cpu, b, ~a, old_carry, flags);
    case 12: result = a | b; break;
    case 13: result = b; break;
    case 14: result = a & ~b; break;
    default: result = ~b; break;
    }
    if (flags) {
        nz(cpu, result);
        cpu->cpsr = (cpu->cpsr & ~C) | (carry ? C : 0);
    }
    return result;
}

static uint32_t reg(const Cpu *cpu, unsigned index, uint32_t visible_pc)
{
    return index == 15 ? visible_pc : cpu->r[index];
}

static void set_reg(Cpu *cpu, unsigned index, uint32_t value)
{
    if (index == 15) {
        value &= cpu->cpsr & T ? ~1u : ~3u;
        cpu->branched = true;
    }
    cpu->r[index] = value;
}

static void exchange(Cpu *cpu, uint32_t target)
{
    cpu->cpsr = (cpu->cpsr & ~T) | (target & 1 ? T : 0);
    set_reg(cpu, 15, target);
}

static unsigned bank_index(unsigned mode)
{
    switch (mode & 31) {
    case 0x11: return 1;
    case 0x12: return 2;
    case 0x13: return 3;
    case 0x17: return 4;
    case 0x1b: return 5;
    default: return 0;
    }
}

static void set_cpsr(Cpu *cpu, uint32_t value)
{
    unsigned old = bank_index(cpu->cpsr), new = bank_index(value);
    if (old != new) {
        for (unsigned i = 0; i < 7; ++i) {
            unsigned from = i < 5 && old != 1 ? 0 : old;
            unsigned to = i < 5 && new != 1 ? 0 : new;
            cpu->bank[from][i] = cpu->r[8 + i];
            cpu->r[8 + i] = cpu->bank[to][i];
        }
    }
    cpu->cpsr = value;
}

void cpu_exception(Cpu *cpu, unsigned mode, uint32_t vector, uint32_t link)
{
    uint32_t old = cpu->cpsr;
    set_cpsr(cpu, (old & ~0x3fu) | mode | 0x80 | (mode == 0x11 ? 0x40 : 0));
    cpu->spsr[bank_index(mode)] = old;
    cpu->r[14] = link;
    set_reg(cpu, 15, vector);
}

static bool software_interrupt(Gba *gba, unsigned call)
{
    if (gba->has_bios) {
        cpu_exception(&gba->cpu, 0x13, 8, gba->cpu.r[15]);
        return true;
    }
    return bios_hle(gba, call);
}

static bool gamepak(uint32_t address)
{
    unsigned region = address >> 24;
    return region >= 8 && region <= 13;
}

void cpu_prefetch(Gba *gba, unsigned idle)
{
    if (!(gba->io[0x205] & 0x40) || !gamepak(gba->prefetch_address))
        return;
    unsigned capacity = 8 * bus_cycles(gba, gba->prefetch_address, 2, true);
    gba->prefetch_cycles += idle;
    if (gba->prefetch_cycles > capacity)
        gba->prefetch_cycles = capacity;
}

static unsigned fetch_cycles(Gba *gba, uint32_t address, unsigned width)
{
    unsigned cycles = bus_cycles(gba, address, width, gba->fetch_sequential);
    if (address == gba->prefetch_address && (gba->io[0x205] & 0x40) &&
        gamepak(address) && (address & 0x1ffff) && gba->prefetch_cycles) {
        unsigned credit = gba->prefetch_cycles < cycles - 1 ? gba->prefetch_cycles : cycles - 1;
        cycles -= credit;
        gba->prefetch_cycles -= credit;
    } else {
        gba->prefetch_cycles = 0;
    }
    gba->prefetch_address = address + width;
    return cycles;
}

static void data_cycles(Gba *gba, uint32_t address, unsigned width, bool sequential, bool load)
{
    unsigned cycles = bus_cycles(gba, address, width, sequential);
    if (address >> 24 >= 8) {
        gba->prefetch_cycles = 0;
        gba->fetch_sequential = false;
    } else {
        cpu_prefetch(gba, cycles);
        if (!(gba->io[0x205] & 0x40))
            gba->fetch_sequential = false;
    }
    /* MMIO timer reads sample the counter before the closing clock edge. */
    bool timer_read = load && timer_counter_address(address);
    gba->step_cycles += cycles - timer_read;
    cpu_sync(gba);
    gba->step_cycles += timer_read;
}

static void internal_cycles(Gba *gba, unsigned cycles)
{
    gba->step_cycles += cycles;
    cpu_prefetch(gba, cycles);
}

static bool block(Gba *gba, unsigned rn, unsigned list, bool load,
                  bool pre, bool up, bool writeback, bool user, uint32_t pc)
{
    Cpu *cpu = &gba->cpu;
    unsigned count = 0, first = 0;
    for (unsigned i = 0; i < 16; ++i)
        count += (list >> i) & 1;
    if (!count) {
        count = 16;
        list = 0x8000;
    }
    while (!(list & (1u << first)))
        ++first;
    uint32_t base = reg(cpu, rn, pc), end = up ? base + 4 * count : base - 4 * count;
    uint32_t address = (up ? base + (pre ? 4 : 0) : end + (pre ? 0 : 4)) & ~3u;
    unsigned bank = bank_index(cpu->cpsr);
    bool restore = user && load && (list & 0x8000) && bank;
    bool update_base = writeback && !(load && (list & (1u << rn)));
    for (unsigned i = first; i < 16; ++i) {
        if (!(list & (1u << i)))
            continue;
        uint32_t *slot = user && !restore && i >= 8 && i < 15 &&
                         (bank == 1 || (bank && i >= 13)) ?
                         &cpu->bank[0][i - 8] : &cpu->r[i];
        data_cycles(gba, address, 4, i != first, load);
        uint32_t value;
        if (load) {
            if (!bus_read(gba, address, 4, &value))
                goto fault;
            if (i == 15) {
                if (restore) {
                    if (update_base)
                        cpu->r[rn] = end;
                    set_cpsr(cpu, cpu->spsr[bank]);
                }
                set_reg(cpu, 15, value);
            } else {
                *slot = value;
            }
        } else {
            value = i == 15 ? pc + 4 : *slot;
            if (writeback && i == rn && i != first)
                value = end;
            if (!bus_write(gba, address, 4, value))
                goto fault;
        }
        address += 4;
    }
    if (update_base && !restore)
        cpu->r[rn] = end;
    internal_cycles(gba, load);
    return true;

fault:
    gba->fault.kind = GBA_FAULT_DATA;
    gba->fault.data_address = address;
    return false;
}

static unsigned multiply_cycles(uint32_t multiplier, bool signed_product)
{
    unsigned count = 1;
    while (count < 4) {
        uint32_t upper = multiplier >> (8 * count);
        if (!upper || (signed_product && upper == (UINT32_MAX >> (8 * count))))
            break;
        ++count;
    }
    return count;
}

static void multiply(Cpu *cpu, uint32_t ins, bool wide)
{
    unsigned hi = (ins >> 16) & 15, lo = (ins >> 12) & 15;
    uint32_t a = cpu->r[ins & 15], b = cpu->r[(ins >> 8) & 15];
    bool accumulate = ins & 0x200000, flags = ins & 0x100000;
    if (wide) {
        uint64_t result = ins & 0x400000 ?
            (uint64_t)((int64_t)(int32_t)a * (int32_t)b) : (uint64_t)a * b;
        if (accumulate)
            result += ((uint64_t)cpu->r[hi] << 32) | cpu->r[lo];
        cpu->r[hi] = (uint32_t)(result >> 32);
        cpu->r[lo] = (uint32_t)result;
        if (flags)
            cpu->cpsr = (cpu->cpsr & ~(N | Z)) | (cpu->r[hi] & N) |
                        (!result ? Z : 0);
    } else {
        cpu->r[hi] = a * b + (accumulate ? cpu->r[lo] : 0);
        if (flags)
            nz(cpu, cpu->r[hi]);
    }
}

static bool memory(Gba *gba, unsigned rd, uint32_t pc, uint32_t address,
                   unsigned width, bool load, bool signed_load)
{
    data_cycles(gba, address, width, false, load);
    internal_cycles(gba, load);
    bool backup = address >> 24 == 14 || address >> 24 == 15;
    uint32_t aligned = backup ? address : address & ~(width - 1);
    uint32_t value;
    if (load) {
        if (signed_load && width == 2 && (address & 1)) {
            width = 1;
            aligned = address;
        }
        if (!bus_read(gba, aligned, width, &value))
            goto fault;
        if (signed_load)
            value = sign_extend(value, width * 8);
        else if (address & (width - 1))
            value = ror(value, 8 * (address & (width - 1)));
        set_reg(&gba->cpu, rd, value);
    } else if (!bus_write(gba, aligned, width, reg(&gba->cpu, rd, pc) >>
                          (backup ? 8 * (address & (width - 1)) : 0))) {
        goto fault;
    }
    return true;

fault:
    gba->fault.kind = GBA_FAULT_DATA;
    gba->fault.data_address = address;
    return false;
}

static bool arm_transfer(Gba *gba, uint32_t ins, uint32_t pc, bool extra)
{
    Cpu *cpu = &gba->cpu;
    unsigned rn = (ins >> 16) & 15, rd = (ins >> 12) & 15;
    bool pre = ins & (1u << 24), writeback = ins & (1u << 21);
    bool load = ins & (1u << 20), up = ins & (1u << 23);
    bool signed_load = false;
    unsigned width;
    uint32_t offset;
    if (extra) {
        unsigned kind = (ins >> 5) & 3;
        bool immediate = ins & (1u << 22);
        if (!kind || (!load && kind != 1) || (!immediate && (ins & 0xf00)))
            return false;
        width = kind == 2 ? 1 : 2;
        signed_load = kind >= 2;
        offset = immediate ? ((ins >> 4) & 0xf0) | (ins & 15)
                           : reg(cpu, ins & 15, pc);
    } else {
        width = ins & (1u << 22) ? 1 : 4;
        offset = ins & 0xfff;
        if (ins & (1u << 25)) {
            if (ins & 0x10)
                return false;
            bool carry = cpu->cpsr & C;
            offset = shift(reg(cpu, ins & 15, pc), (ins >> 5) & 3,
                           (ins >> 7) & 31, true, &carry);
        }
    }
    if ((rd == 15 && width != 4) ||
        ((!pre || writeback) && (rn == 15 || (load && rn == rd))) ||
        (extra && !pre && writeback))
        return false;
    uint32_t base = reg(cpu, rn, pc);
    uint32_t updated = up ? base + offset : base - offset;
    if (!memory(gba, rd, pc + 4, pre ? updated : base, width, load, signed_load))
        return false;
    if (!pre || writeback)
        cpu->r[rn] = updated;
    return true;
}

static bool arm(Gba *gba, uint32_t ins, uint32_t pc)
{
    Cpu *cpu = &gba->cpu;
    unsigned cond = ins >> 28;
    if (cond == 15)
        return false;
    if (!condition(cpu, cond))
        return true;
    if ((ins & 0x0ffffff0) == 0x012fff10) {
        exchange(cpu, reg(cpu, ins & 15, pc));
        return true;
    }
    if ((ins & 0x0e000000) == 0x0a000000) {
        if (ins & (1u << 24))
            cpu->r[14] = pc - 4;
        set_reg(cpu, 15, pc + sign_extend(ins & 0xffffff, 24) * 4);
        return true;
    }
    if ((ins & 0x0f000000) == 0x0f000000)
        return software_interrupt(gba, (ins >> 16) & 255);
    if ((ins & 0x0e000000) == 0x08000000)
        return block(gba, (ins >> 16) & 15, ins & 0xffff, ins & 0x100000,
                     ins & 0x1000000, ins & 0x800000, ins & 0x200000,
                     ins & 0x400000, pc);
    if ((ins & 0x0fbf0fff) == 0x010f0000) {
        unsigned bank = bank_index(cpu->cpsr);
        set_reg(cpu, (ins >> 12) & 15,
                ins & 0x400000 && bank ? cpu->spsr[bank] : cpu->cpsr);
        return true;
    }
    if ((ins & 0x0db0f000) == 0x0120f000 &&
        ((ins & 0x2000000) || !(ins & 0xff0))) {
        uint32_t mask = (ins & 0x80000 ? N | Z | C | V : 0) |
                        (ins & 0x10000 ? 0xff : 0);
        uint32_t value = ins & 0x2000000 ? ror(ins & 255, ((ins >> 8) & 15) * 2)
                                         : reg(cpu, ins & 15, pc);
        unsigned bank = bank_index(cpu->cpsr);
        if (ins & 0x400000) {
            if (bank)
                cpu->spsr[bank] = (cpu->spsr[bank] & ~mask) | (value & mask);
        } else {
            mask &= (cpu->cpsr & 31) == 0x10 ? 0xf0000000u : ~T;
            set_cpsr(cpu, (cpu->cpsr & ~mask) | (value & mask));
        }
        return true;
    }
    if ((ins & 0x0fc000f0) == 0x00000090 || (ins & 0x0f8000f0) == 0x00800090) {
        bool signed_product = !(ins & 0x800000) || (ins & 0x400000);
        internal_cycles(gba, multiply_cycles(cpu->r[(ins >> 8) & 15], signed_product) +
                        !!(ins & 0x800000) + !!(ins & 0x200000));
        multiply(cpu, ins, ins & 0x800000);
        return true;
    }
    if ((ins & 0x0fb00ff0) == 0x01000090) {
        unsigned rn = (ins >> 16) & 15, rd = (ins >> 12) & 15, rm = ins & 15;
        uint32_t source = reg(cpu, rm, pc), address = reg(cpu, rn, pc);
        unsigned width = ins & 0x400000 ? 1 : 4;
        if (!memory(gba, rd, pc, address, width, true, false))
            return false;
        data_cycles(gba, address, width, false, false);
        if (!bus_write(gba, address & ~(width - 1), width, source)) {
            gba->fault.kind = GBA_FAULT_DATA;
            gba->fault.data_address = address;
            return false;
        }
        return true;
    }
    if ((ins & 0x0c000000) == 0x04000000)
        return arm_transfer(gba, ins, pc, false);
    if ((ins & 0x0e000090) == 0x00000090)
        return arm_transfer(gba, ins, pc, true);
    if (ins & 0x0c000000)
        return false;

    unsigned op = (ins >> 21) & 15, rd = (ins >> 12) & 15;
    unsigned rn = (ins >> 16) & 15;
    bool flags = ins & (1u << 20);
    bool test = op >= 8 && op <= 11;
    if (test && (!flags || rd != 0))
        return false;
    bool carry = cpu->cpsr & C;
    uint32_t operand, a = reg(cpu, rn, pc);
    if (ins & (1u << 25)) {
        unsigned rotate = ((ins >> 8) & 15) * 2;
        operand = ror(ins & 255, rotate);
        if (rotate)
            carry = (operand & N) != 0;
    } else {
        bool by_register = ins & 0x10;
        unsigned rs = (ins >> 8) & 15;
        if (by_register && rs == 15)
            return false;
        if (by_register) {
            internal_cycles(gba, 1);
            a = reg(cpu, rn, pc + 4);
        }
        unsigned amount = by_register ? cpu->r[rs] & 255 : (ins >> 7) & 31;
        operand = shift(reg(cpu, ins & 15, pc + (by_register ? 4 : 0)),
                        (ins >> 5) & 3, amount, !by_register, &carry);
    }
    unsigned bank = bank_index(cpu->cpsr);
    bool restore = !test && flags && rd == 15 && bank;
    uint32_t result = alu(cpu, op, a, operand, carry, flags && !restore);
    if (restore)
        set_cpsr(cpu, cpu->spsr[bank]);
    if (!test)
        set_reg(cpu, rd, result);
    return true;
}

static void thumb_alu(Gba *gba, unsigned ins)
{
    Cpu *cpu = &gba->cpu;
    unsigned op = (ins >> 6) & 15, rd = ins & 7;
    uint32_t a = cpu->r[rd], b = cpu->r[(ins >> 3) & 7];
    bool carry = cpu->cpsr & C;
    switch (op) {
    case 2: case 3: case 4: case 7:
        internal_cycles(gba, 1);
        b = shift(a, op == 7 ? 3 : op - 2, b & 255, false, &carry);
        cpu->r[rd] = alu(cpu, 13, 0, b, carry, true);
        return;
    case 8: alu(cpu, 8, a, b, carry, true); return;
    case 9: cpu->r[rd] = add(cpu, 0, ~b, true, true); return;
    case 10: case 11: alu(cpu, op, a, b, carry, true); return;
    case 13:
        internal_cycles(gba, multiply_cycles(a, true));
        cpu->r[rd] = a * b;
        nz(cpu, cpu->r[rd]);
        return;
    default: cpu->r[rd] = alu(cpu, op, a, b, carry, true); return;
    }
}

static bool thumb(Gba *gba, unsigned ins, uint32_t pc)
{
    Cpu *cpu = &gba->cpu;
    unsigned rd = ins & 7, rs = (ins >> 3) & 7;
    bool carry = cpu->cpsr & C;
    if ((ins & 0xe000) == 0) {
        if ((ins & 0x1800) == 0x1800) {
            unsigned field = (ins >> 6) & 7;
            uint32_t b = ins & 0x400 ? field : cpu->r[field];
            cpu->r[rd] = alu(cpu, ins & 0x200 ? 2 : 4, cpu->r[rs], b, carry, true);
        } else {
            uint32_t b = shift(cpu->r[rs], (ins >> 11) & 3,
                               (ins >> 6) & 31, true, &carry);
            cpu->r[rd] = alu(cpu, 13, 0, b, carry, true);
        }
    } else if ((ins & 0xe000) == 0x2000) {
        static const unsigned ops[] = {13, 10, 4, 2};
        unsigned op = ops[(ins >> 11) & 3];
        rd = (ins >> 8) & 7;
        uint32_t value = alu(cpu, op, cpu->r[rd], ins & 255, carry, true);
        if (op != 10)
            cpu->r[rd] = value;
    } else if ((ins & 0xfc00) == 0x4000) {
        thumb_alu(gba, ins);
    } else if ((ins & 0xfc00) == 0x4400) {
        unsigned op = (ins >> 8) & 3;
        rd |= (ins >> 4) & 8;
        uint32_t b = reg(cpu, (ins >> 3) & 15, pc);
        if (op == 3) {
            if (ins & 0x87)
                return false;
            exchange(cpu, b);
        } else if (op == 1) {
            alu(cpu, 10, reg(cpu, rd, pc), b, carry, true);
        } else {
            set_reg(cpu, rd, op == 0 ? reg(cpu, rd, pc) + b : b);
        }
    } else if ((ins & 0xf800) == 0x4800) {
        return memory(gba, (ins >> 8) & 7, pc, (pc & ~3u) + (ins & 255) * 4,
                      4, true, false);
    } else if ((ins & 0xf000) == 0x5000) {
        static const unsigned widths[] = {4, 2, 1, 1, 4, 2, 1, 2};
        unsigned op = (ins >> 9) & 7;
        return memory(gba, rd, pc, cpu->r[rs] + cpu->r[(ins >> 6) & 7],
                      widths[op], op >= 3, op == 3 || op == 7);
    } else if ((ins & 0xe000) == 0x6000 || (ins & 0xf000) == 0x8000) {
        unsigned width = ins & 0x8000 ? 2 : ins & 0x1000 ? 1 : 4;
        return memory(gba, rd, pc, cpu->r[rs] + ((ins >> 6) & 31) * width,
                      width, ins & 0x800, false);
    } else if ((ins & 0xf000) == 0x9000) {
        return memory(gba, (ins >> 8) & 7, pc, cpu->r[13] + (ins & 255) * 4,
                      4, ins & 0x800, false);
    } else if ((ins & 0xf000) == 0xa000) {
        cpu->r[(ins >> 8) & 7] = (ins & 0x800 ? cpu->r[13] : pc & ~3u) +
                                  (ins & 255) * 4;
    } else if ((ins & 0xff00) == 0xb000) {
        unsigned amount = (ins & 127) * 4;
        cpu->r[13] += ins & 128 ? 0u - amount : amount;
    } else if ((ins & 0xf600) == 0xb400) {
        bool load = ins & 0x800;
        unsigned list = (ins & 255) | (ins & 0x100 ? 1u << (load ? 15 : 14) : 0);
        return block(gba, 13, list, load, !load, load, true, false, pc);
    } else if ((ins & 0xf000) == 0xc000) {
        return block(gba, (ins >> 8) & 7, ins & 255, ins & 0x800,
                     false, true, true, false, pc);
    } else if ((ins & 0xf000) == 0xd000) {
        unsigned cond = (ins >> 8) & 15;
        if (cond == 15)
            return software_interrupt(gba, ins & 255);
        if (cond == 14)
            return false;
        if (condition(cpu, cond))
            set_reg(cpu, 15, pc + sign_extend(ins & 255, 8) * 2);
    } else if ((ins & 0xf800) == 0xe000) {
        set_reg(cpu, 15, pc + sign_extend(ins & 0x7ff, 11) * 2);
    } else if ((ins & 0xf800) == 0xf000) {
        cpu->r[14] = pc + sign_extend(ins & 0x7ff, 11) * 4096;
    } else if ((ins & 0xf800) == 0xf800) {
        set_reg(cpu, 15, cpu->r[14] + (ins & 0x7ff) * 2);
        cpu->r[14] = (pc - 2) | 1;
    } else {
        return false;
    }
    return true;
}

bool cpu_step(Gba *gba)
{
    Cpu *cpu = &gba->cpu;
    bool is_thumb = cpu->cpsr & T;
    uint32_t address = cpu->r[15], opcode;
    unsigned width = is_thumb ? 2 : 4;
    if (gba->hle_irq && address == 0x00003ff0) {
        uint32_t stack = cpu->r[13], link;
        for (unsigned i = 0; i < 4; ++i)
            bus_read(gba, stack + 4 * i, 4, &cpu->r[i]);
        bus_read(gba, stack + 16, 4, &cpu->r[12]);
        bus_read(gba, stack + 20, 4, &link);
        cpu->r[13] += 24;
        set_cpsr(cpu, cpu->spsr[2]);
        set_reg(cpu, 15, link - 4);
        gba->hle_irq = false;
        gba->bios_latch = 0xe25ef004;
        gba->step_cycles = 9;
        gba->fetch_sequential = false;
        return true;
    }
    gba->step_cycles = fetch_cycles(gba, address, width);
    gba->fetch_sequential = true;
    gba->executing = address;
    cpu->branched = false;
    if (!bus_fetch(gba, address, width, &opcode)) {
        if (gba->has_bios) {
            cpu_exception(cpu, 0x17, 0x0c, address + 4);
            return true;
        }
        gba->fault = (GbaFault){.kind = GBA_FAULT_FETCH, .address = address,
                                .thumb = is_thumb};
        return false;
    }
    if (gba->has_bios && address < sizeof(gba->bios)) {
        uint32_t ahead = (address + 2 * width) & ~3u;
        bus_read(gba, ahead < sizeof(gba->bios) ? ahead : address & ~3u, 4, &gba->bios_latch);
    }
    gba->open_bus = is_thumb ? opcode * 0x10001u : opcode;
    cpu->r[15] += width;
    if (is_thumb ? thumb(gba, opcode, address + 4) : arm(gba, opcode, address + 8)) {
        if (cpu->branched) {
            gba->prefetch_cycles = 0;
            unsigned target_width = cpu->cpsr & T ? 2 : 4;
            gba->step_cycles += bus_cycles(gba, cpu->r[15], target_width, false) +
                bus_cycles(gba, cpu->r[15] + target_width, target_width, true);
            gba->fetch_sequential = true;
        }
        return true;
    }
    if (gba->has_bios && gba->fault.kind != GBA_FAULT_SWI) {
        bool data = gba->fault.kind == GBA_FAULT_DATA;
        cpu_exception(cpu, data ? 0x17 : 0x1b, data ? 0x10 : 4,
                      address + (data ? 8 : width));
        gba->fault = (GbaFault){0};
        return true;
    }
    gba->fault.address = address;
    gba->fault.opcode = opcode;
    gba->fault.thumb = is_thumb;
    gba->fault.has_opcode = true;
    if (gba->fault.kind == GBA_FAULT_NONE)
        gba->fault.kind = GBA_FAULT_OPCODE;
    return false;
}

bool cpu_irq(Gba *gba)
{
    Cpu *cpu = &gba->cpu;
    uint32_t next = cpu->r[15], handler = 0;
    if (!gba->has_bios) {
        bus_read(gba, 0x03007ffc, 4, &handler);
        if (!handler || gba->hle_irq)
            return false;
    }
    cpu_exception(cpu, 0x12, 0x18, next + 4);
    if (!gba->has_bios) {
        gba->hle_irq = true;
        gba->bios_latch = 0xe55ec002;
        cpu->r[13] -= 24;
        for (unsigned i = 0; i < 4; ++i)
            bus_write(gba, cpu->r[13] + 4 * i, 4, cpu->r[i]);
        bus_write(gba, cpu->r[13] + 16, 4, cpu->r[12]);
        bus_write(gba, cpu->r[13] + 20, 4, cpu->r[14]);
        cpu->r[0] = 0x04000000;
        cpu->r[14] = 0x3ff0;
        exchange(cpu, handler);
    }
    gba->fetch_sequential = false;
    gba->prefetch_cycles = 0;
    return true;
}
