#include "internal.h"

#include <string.h>

static const unsigned envelope_reg[] = {0x63, 0x69, 0x73, 0x79};
static const unsigned frequency_reg[] = {0x64, 0x6c, 0x74, 0x7c};

void audio_write(Gba *gba, unsigned offset, uint8_t value)
{
    Audio *audio = &gba->audio;
    if (offset >= 0xa0) {
        AudioFifo *fifo = &audio->fifo[(offset - 0xa0) / 4];
        if (fifo->count < sizeof(fifo->data)) {
            fifo->data[(fifo->read + fifo->count) & 31] = value;
            ++fifo->count;
        }
        return;
    }
    if (offset >= 0x90) {
        audio->wave[!(gba->io[0x70] & 64)][offset - 0x90] = value;
        return;
    }
    if (offset == 0x84) {
        if (!(value & 128)) {
            memset(audio->psg, 0, sizeof(audio->psg));
            memset(gba->io + 0x60, 0, 0x22);
            audio->sequencer = 0;
        }
        gba->io[offset] = value & 128;
        return;
    }
    if (offset < 0x82 && !(gba->io[0x84] & 128))
        return;
    if (offset == 0x83) {
        for (unsigned i = 0; i < 2; ++i)
            if (value & (8u << (4 * i)))
                audio->fifo[i] = (AudioFifo){0};
        value &= 0x77;
    }
    gba->io[offset] = value;
    for (unsigned i = 0; i < 4; ++i) {
        PsgChannel *channel = &audio->psg[i];
        unsigned env = gba->io[envelope_reg[i]], freq = frequency_reg[i];
        bool dac = i == 2 ? (gba->io[0x70] & 128) != 0 : (env & 0xf8) != 0;
        if (!dac)
            channel->enabled = false;
        if (offset == envelope_reg[i] - 1 && i != 2)
            channel->length = 64 - (value & 63);
        if (offset == 0x72 && i == 2)
            channel->length = 256 - value;
        if (offset == freq || offset == freq + 1)
            channel->frequency = le16(gba->io + freq) & 2047;
        if (offset != freq + 1 || !(value & 128))
            continue;
        if (!channel->length)
            channel->length = i == 2 ? 256 : 64;
        channel->volume = env >> 4;
        channel->envelope = env & 7;
        channel->shadow = channel->frequency;
        channel->sweep = (gba->io[0x60] >> 4) & 7;
        channel->phase = 0;
        channel->lfsr = 0x7fff;
        channel->enabled = dac;
    }
}

void audio_timer(Gba *gba, unsigned timer)
{
    if (timer > 1 || !(gba->io[0x84] & 128))
        return;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned control = gba->io[0x83] >> (4 * i);
        if (((control >> 2) & 1) != timer)
            continue;
        AudioFifo *fifo = &gba->audio.fifo[i];
        if (fifo->count) {
            fifo->sample = (int8_t)fifo->data[fifo->read];
            fifo->read = (fifo->read + 1) & 31;
            --fifo->count;
        }
        if (fifo->count <= 16)
            dma_fifo(gba, i);
    }
}

static void sequence(Gba *gba)
{
    unsigned step = gba->audio.sequencer++ & 7;
    for (unsigned i = 0; i < 4; ++i) {
        PsgChannel *channel = &gba->audio.psg[i];
        if (!(step & 1) && (gba->io[frequency_reg[i] + 1] & 64) &&
            channel->length && !--channel->length)
            channel->enabled = false;
        unsigned env = gba->io[envelope_reg[i]];
        if (step == 7 && i != 2 && channel->envelope && !--channel->envelope) {
            channel->envelope = env & 7;
            if (env & 8) {
                if (channel->volume < 15)
                    ++channel->volume;
            } else if (channel->volume) {
                --channel->volume;
            }
        }
    }
    PsgChannel *sweep = &gba->audio.psg[0];
    unsigned reg = gba->io[0x60];
    if ((step & 3) == 2 && sweep->sweep && !--sweep->sweep) {
        sweep->sweep = (reg >> 4) & 7;
        unsigned shift = reg & 7;
        if (shift) {
            unsigned delta = sweep->shadow >> shift;
            unsigned next = reg & 8 ? sweep->shadow - delta : sweep->shadow + delta;
            if (next > 2047)
                sweep->enabled = false;
            else
                sweep->frequency = sweep->shadow = next;
        }
    }
}

static int psg_sample(Gba *gba, unsigned i)
{
    PsgChannel *channel = &gba->audio.psg[i];
    if (!channel->enabled)
        return 0;
    unsigned period;
    if (i == 3) {
        unsigned noise = gba->io[0x7c];
        unsigned divisor = noise & 7;
        period = (divisor ? divisor * 32 : 16) << (noise >> 4);
        channel->phase += 512;
        while (channel->phase >= period) {
            channel->phase -= period;
            unsigned feedback = (channel->lfsr ^ (channel->lfsr >> 1)) & 1;
            channel->lfsr = (uint16_t)((channel->lfsr >> 1) | (feedback << 14));
            if (noise & 8)
                channel->lfsr = (uint16_t)((channel->lfsr & ~64u) | (feedback << 6));
        }
        return channel->lfsr & 1 ? -(int)channel->volume : (int)channel->volume;
    }
    unsigned wave = gba->io[0x70];
    unsigned phases = i == 2 ? (wave & 32 ? 64 : 32) : 8;
    unsigned tick = (2048 - channel->frequency) * (i == 2 ? 8 : 16);
    period = tick * phases;
    channel->phase = (channel->phase + 512) % period;
    unsigned position = channel->phase / tick;
    if (i == 2) {
        unsigned bank = ((wave >> 6) & 1) ^ (position / 32);
        unsigned sample = gba->audio.wave[bank][(position & 31) / 2];
        sample = position & 1 ? sample & 15 : sample >> 4;
        int centered = (int)sample * 2 - 15;
        unsigned volume = (gba->io[0x73] >> 5) & 3;
        return gba->io[0x73] & 128 ? centered * 3 / 4 :
               volume ? centered / (1 << (volume - 1)) : 0;
    }
    static const unsigned duty[] = {1, 2, 4, 6};
    unsigned shape = gba->io[envelope_reg[i] - 1] >> 6;
    return position < duty[shape] ? (int)channel->volume : -(int)channel->volume;
}

void audio_tick(Gba *gba)
{
    Audio *audio = &gba->audio;
    if (!(gba->cycles & 32767))
        sequence(gba);
    int out[2] = {0, 0};
    if (gba->io[0x84] & 128) {
        int bias = (int)(le16(gba->io + 0x88) & 0x3ff);
        unsigned route = gba->io[0x81], volume = gba->io[0x80], mix = gba->io[0x82];
        for (unsigned i = 0; i < 4; ++i) {
            int sample = psg_sample(gba, i);
            for (unsigned side = 0; side < 2; ++side)
                if (route & (1u << (i + (1 - side) * 4)))
                    out[side] += sample * (int)(1 + ((volume >> ((1 - side) * 4)) & 7));
        }
        for (unsigned side = 0; side < 2; ++side) {
            out[side] = out[side] * (1 << (mix & 3)) / 16;
            for (unsigned i = 0; i < 2; ++i)
                if (gba->io[0x83] & (1u << (i * 4 + 1 - side)))
                    out[side] += audio->fifo[i].sample * (mix & (4u << i) ? 4 : 2);
            int biased = out[side] + bias;
            if (biased > 1023) biased = 1023;
            if (biased < 0) biased = 0;
            /* PWM clips around the bias. Remove that idle level for host PCM. */
            int centered = biased - bias;
            if (centered > 511) centered = 511;
            if (centered < -512) centered = -512;
            out[side] = centered;
        }
    }
    if (audio->count == 4096) {
        audio->read = (audio->read + 1) & 4095;
        --audio->count;
    }
    unsigned index = (audio->read + audio->count++) & 4095;
    audio->samples[index][0] = (int16_t)(out[0] * 64);
    audio->samples[index][1] = (int16_t)(out[1] * 64);
}

size_t gba_read_audio(Gba *gba, int16_t *stereo, size_t frames)
{
    Audio *audio = &gba->audio;
    if (frames > audio->count)
        frames = audio->count;
    for (size_t i = 0; i < frames; ++i) {
        stereo[2 * i] = audio->samples[audio->read][0];
        stereo[2 * i + 1] = audio->samples[audio->read][1];
        audio->read = (audio->read + 1) & 4095;
    }
    audio->count -= (unsigned)frames;
    return frames;
}
