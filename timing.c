#include "internal.h"

/* Allow the peripheral IRQ line to settle before an instruction boundary
 * can accept it. Exception refill and the BIOS dispatcher are charged separately. */
enum { IRQ_SIGNAL_CYCLES = 4, IRQ_HLE_ENTRY_CYCLES = 20 };

static void update_irq_signal(Gba *gba)
{
    if (!(le16(gba->io + 0x200) & le16(gba->io + 0x202)))
        gba->irq_due = 0;
    else if (!gba->irq_due)
        gba->irq_due = gba->cycles + IRQ_SIGNAL_CYCLES;
}

void irq_raise(Gba *gba, unsigned mask)
{
    gba->io[0x202] |= (uint8_t)mask;
    gba->io[0x203] |= (uint8_t)(mask >> 8);
    update_irq_signal(gba);
}

void keypad_check(Gba *gba)
{
    unsigned control = le16(gba->io + 0x132), mask = control & 0x3ff;
    unsigned pressed = gba->pressed & mask;
    bool match = mask && (control & 0x8000 ? pressed == mask : pressed != 0);
    if (match && !gba->key_match && (control & 0x4000))
        irq_raise(gba, 0x1000);
    gba->key_match = match;
}

unsigned bus_cycles(const Gba *gba, uint32_t address, unsigned width, bool sequential)
{
    static const unsigned first[] = {4, 3, 2, 8};
    unsigned region = address >> 24, wait = le16(gba->io + 0x204);
    if (region >= 8 && region <= 13) {
        unsigned bank = (region - 8) / 2;
        unsigned next = wait & (1u << (4 + 3 * bank)) ? 1 : 2u << bank;
        unsigned initial = first[(wait >> (2 + 3 * bank)) & 3];
        return 1 + (sequential && (address & 0x1ffff) ? next : initial) +
               (width == 4 ? 1 + next : 0);
    }
    if (region == 14 || region == 15)
        return 1 + first[wait & 3];
    if (region == 2)
        return (16 - ((gba->mem_control >> 24) & 15)) * (width == 4 ? 2 : 1);
    return width == 4 && (region == 5 || region == 6) ? 2 : 1;
}

static unsigned dma_control(const Gba *gba, unsigned channel)
{
    return le16(gba->io + 0xba + 12 * channel);
}

static void schedule_dma(Gba *gba, unsigned channel, bool fifo)
{
    Dma *dma = &gba->dma[channel];
    if (dma->pending)
        return;
    unsigned mask = channel == 3 ? 0xffff : 0x3fff;
    unsigned count = le16(gba->io + 0xb8 + 12 * channel) & mask;
    dma->remaining = fifo ? 4 : count ? count : mask + 1;
    dma->pending = true;
    dma->sequential = false;
    dma->capture_last = false;
}

void dma_request(Gba *gba, unsigned timing)
{
    for (unsigned channel = 0; channel < 4; ++channel)
        if ((dma_control(gba, channel) & 0xb000) == (0x8000 | timing << 12))
            schedule_dma(gba, channel, false);
}

void dma_capture(Gba *gba)
{
    if (gba->line < 2 || gba->line >= GBA_HEIGHT + 2 ||
        (dma_control(gba, 3) & 0xb800) != 0xb000)
        return;
    schedule_dma(gba, 3, false);
    if (gba->line == GBA_HEIGHT + 1)
        gba->dma[3].capture_last = true;
}

void dma_fifo(Gba *gba, unsigned fifo)
{
    for (unsigned channel = 1; channel <= 2; ++channel)
        if ((dma_control(gba, channel) & 0xb000) == 0xb000 &&
            gba->dma[channel].dst == 0x040000a0 + 4 * fifo)
            schedule_dma(gba, channel, true);
}

void io_written(Gba *gba, unsigned offset, unsigned width, unsigned old_control)
{
    if (offset <= 5 && offset + width > 5 && old_control != gba->line &&
        gba->io[5] == gba->line && (gba->io[4] & 0x20))
        irq_raise(gba, 4);
    if (offset < 0x204 && offset + width > 0x200)
        update_irq_signal(gba);
    if (offset < 0x206 && offset + width > 0x204)
        gba->prefetch_cycles = 0;
    if (offset < 0x40 && offset + width > 0x28)
        video_reference_write(gba, offset, width);
    if (offset >= 0xb0 && offset < 0xe0) {
        unsigned channel = (offset - 0xb0) / 12, control = dma_control(gba, channel);
        Dma *dma = &gba->dma[channel];
        if (!(control & 0x8000)) {
            dma->pending = false;
        } else if (!(old_control & 0x8000)) {
            unsigned base = 0xb0 + 12 * channel;
            dma->src = le32(gba->io + base) & (channel ? 0x0fffffff : 0x07ffffff);
            dma->dst = le32(gba->io + base + 4) & (channel == 3 ? 0x0fffffff : 0x07ffffff);
            if (!(control & 0x3000))
                schedule_dma(gba, channel, false);
        }
    }
    if (offset >= 0x100 && offset < 0x110) {
        unsigned base = offset & ~3u;
        if ((gba->io[base + 2] & 0x80) && !(old_control & 0x80)) {
            Timer *timer = &gba->timers[(base - 0x100) / 4];
            timer->counter = (uint16_t)le16(gba->io + base);
            /* The first divider edge is eligible two clocks after enable. */
            timer->first_tick = gba->cycles + 2;
        }
    }
    if (offset < 0x134 && offset + width > 0x132) {
        gba->key_match = false;
        keypad_check(gba);
    }
}

static void tick_timers(Gba *gba)
{
    static const unsigned divisor[] = {1, 64, 256, 1024};
    bool carry = false;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned base = 0x100 + 4 * i, control = gba->io[base + 2];
        Timer *timer = &gba->timers[i];
        bool increment = false;
        if ((control & 0x80) && gba->cycles >= timer->first_tick) {
            if (i && (control & 4))
                increment = carry;
            else
                increment = !(gba->cycles & (divisor[control & 3] - 1));
        }
        carry = increment && ++timer->counter == 0;
        if (carry) {
            timer->counter = (uint16_t)le16(gba->io + base);
            audio_timer(gba, i);
            if (control & 0x40)
                irq_raise(gba, 8u << i);
        }
    }
}

static void advance(Gba *gba, unsigned cycles)
{
    while (cycles--) {
        ++gba->cycles;
        tick_timers(gba);
        gba->frames += display_tick(gba);
        if (!(gba->cycles & 511))
            audio_tick(gba);
    }
}

static void transfer(Gba *gba, unsigned channel)
{
    Dma *dma = &gba->dma[channel];
    unsigned control = dma_control(gba, channel), timing = (control >> 12) & 3;
    bool fifo = timing == 3 && (channel == 1 || channel == 2);
    unsigned width = fifo || (control & 0x400) ? 4 : 2;
    unsigned src_mode = (control >> 7) & 3, dst_mode = (control >> 5) & 3;
    uint32_t src = dma->src & ~(width - 1), dst = dma->dst & ~(width - 1), value = 0;
    if (!dma->sequential)
        advance(gba, 2);
    unsigned read_cycles = bus_cycles(gba, src, width, dma->sequential);
    bool io_read = io_bus_address(src);
    advance(gba, read_cycles - io_read);
    if (!dma->sequential && width == 2 && eeprom_address(gba, dst))
        eeprom_begin(gba, dma->remaining);
    if (src >= 0x02000000 && src < 0x0e000000) {
        bus_read(gba, src, width, &value);
        dma->latch = width == 2 ? value * 0x10001u : value;
    } else {
        value = width == 2 && (dst & 2) ? dma->latch >> 16 : dma->latch;
    }
    advance(gba, bus_cycles(gba, dst, width, dma->sequential) + io_read);
    bus_write(gba, dst, width, value);
    dma->sequential = true;
    if (src_mode < 2)
        dma->src += src_mode ? 0u - width : width;
    if (!fifo && dst_mode != 2)
        dma->dst += dst_mode == 1 ? 0u - width : width;
    if (!--dma->remaining) {
        dma->pending = false;
        if (control & 0x4000)
            irq_raise(gba, 0x100u << channel);
        if (!timing || !(control & 0x200) || dma->capture_last)
            gba->io[0xbb + 12 * channel] &= 0x7f;
        else if (dst_mode == 3)
            dma->dst = le32(gba->io + 0xb4 + 12 * channel) & (channel == 3 ? 0x0fffffff : 0x07ffffff);
    }
    gba->fetch_sequential = false;
    gba->prefetch_cycles = 0;
}

void cpu_sync(Gba *gba)
{
    if (gba->clocked_cpu) {
        advance(gba, gba->step_cycles);
        gba->step_cycles = 0;
    }
}

void scheduler_step(Gba *gba)
{
    for (unsigned channel = 0; channel < 4; ++channel) {
        if (gba->dma[channel].pending) {
            transfer(gba, channel);
            return;
        }
    }
    unsigned pending = le16(gba->io + 0x200) & le16(gba->io + 0x202);
    if (gba->wait_irq && !gba->hle_irq) {
        unsigned flags = le16(gba->iwram + 0x7ff8);
        if (flags & gba->wait_irq) {
            bus_write(gba, 0x03007ff8, 2, flags & ~gba->wait_irq);
            gba->wait_irq = 0;
            gba->halted = false;
        } else {
            gba->halted = true;
        }
    }
    if (pending && !gba->wait_irq)
        gba->halted = false;
    bool eligible = pending && gba->irq_due && gba->cycles >= gba->irq_due &&
                    (gba->io[0x208] & 1) && !(gba->cpu.cpsr & 0x80);
    if (eligible && cpu_irq(gba)) {
        gba->halted = false;
        advance(gba, gba->has_bios ? 3 : IRQ_HLE_ENTRY_CYCLES);
    } else if (gba->halted) {
        advance(gba, 1);
    } else {
        gba->clocked_cpu = true;
        if (cpu_step(gba))
            cpu_sync(gba);
        gba->clocked_cpu = false;
    }
}
