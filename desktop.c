#define _POSIX_C_SOURCE 200809L
#include "gba.h"

#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint16_t button(SDL_Scancode key)
{
    switch (key) {
    case SDL_SCANCODE_UP: return GBA_UP;
    case SDL_SCANCODE_DOWN: return GBA_DOWN;
    case SDL_SCANCODE_LEFT: return GBA_LEFT;
    case SDL_SCANCODE_RIGHT: return GBA_RIGHT;
    case SDL_SCANCODE_Z: return GBA_A;
    case SDL_SCANCODE_X: return GBA_B;
    case SDL_SCANCODE_A: return GBA_L;
    case SDL_SCANCODE_S: return GBA_R;
    case SDL_SCANCODE_RETURN: return GBA_START;
    case SDL_SCANCODE_BACKSPACE: return GBA_SELECT;
    default: return 0;
    }
}

static bool run_frame(Gba *gba)
{
    if (gba_run_frame(gba))
        return true;
    const GbaFault *fault = gba_fault(gba);
    const char *reason = fault->kind == GBA_FAULT_FETCH ? "invalid fetch" :
                         fault->kind == GBA_FAULT_DATA ? "invalid data access" :
                         fault->kind == GBA_FAULT_SWI ? "unknown BIOS SWI" :
                         "unsupported instruction";
    fprintf(stderr, "%s %s at 0x%08" PRIx32, fault->thumb ? "Thumb" : "ARM",
            reason, fault->address);
    if (fault->has_opcode)
        fprintf(stderr, ", opcode 0x%0*" PRIx32, fault->thumb ? 4 : 8, fault->opcode);
    if (fault->kind == GBA_FAULT_DATA)
        fprintf(stderr, ", data address 0x%08" PRIx32, fault->data_address);
    if (fault->kind == GBA_FAULT_SWI)
        fprintf(stderr, ", service 0x%02" PRIx32, fault->data_address);
    fputc('\n', stderr);
    return false;
}

typedef struct {
    double *work, sum, elapsed;
    size_t count, capacity, missed, queue_empty_events;
    bool enabled, incomplete, audio_monitored;
} Stats;

static void record_work(Stats *stats, double ms)
{
    if (!stats->enabled)
        return;
    if (stats->count == stats->capacity) {
        if (stats->capacity > SIZE_MAX / sizeof(double) / 2) {
            stats->incomplete = true;
            return;
        }
        size_t capacity = stats->capacity ? stats->capacity * 2 : 1024;
        double *work = realloc(stats->work, capacity * sizeof(*work));
        if (!work) {
            stats->incomplete = true;
            return;
        }
        stats->work = work;
        stats->capacity = capacity;
    }
    stats->work[stats->count++] = ms;
    stats->sum += ms;
}

static int compare_work(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void print_stats(Stats *stats)
{
    if (!stats->count)
        return;
    qsort(stats->work, stats->count, sizeof(*stats->work), compare_work);
    size_t p95 = stats->count - stats->count / 20 - 1;
    printf("%zu frames, %.3f Hz, work mean %.3f ms, p95 %.3f ms, "
           "%zu missed deadlines, ",
           stats->count, stats->elapsed > 0 ? stats->count / stats->elapsed : 0,
           stats->sum / stats->count, stats->work[p95], stats->missed);
    if (stats->audio_monitored)
        printf("%zu audio queue-empty events", stats->queue_empty_events);
    else
        fputs("audio queue-empty events unavailable", stdout);
    puts(stats->incomplete ? " (incomplete samples)" : "");
}

static void pace(double *deadline, uint64_t frequency, Stats *stats)
{
    const double frame_ticks = (double)frequency * (1232 * 228) / 16777216;
    *deadline += frame_ticks;
    double now = (double)SDL_GetPerformanceCounter();
    if (*deadline < now)
        ++stats->missed;
    if (*deadline + frame_ticks < now)
        *deadline = now;
    while (now < *deadline) {
        double ms = (*deadline - now) * 1000 / frequency;
        if (ms >= 1)
            SDL_Delay((uint32_t)ms);
        now = (double)SDL_GetPerformanceCounter();
    }
}

/* 512 samples at 32 kHz is exactly 16 ms, including on SDL's dummy driver. */
enum { PLAYBACK_RATE = 32000 };

static size_t playback_samples(int16_t *samples, size_t count, unsigned *phase)
{
    size_t output = 0;
    for (size_t i = 0; i < count; ++i) {
        *phase += PLAYBACK_RATE;
        if (*phase >= GBA_AUDIO_RATE) {
            *phase -= GBA_AUDIO_RATE;
            samples[output * 2] = samples[i * 2];
            samples[output * 2 + 1] = samples[i * 2 + 1];
            ++output;
        }
    }
    return output;
}

static bool desktop(Gba *gba, unsigned long limit, Stats *stats)
{
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetHintWithPriority(SDL_HINT_RENDER_SCALE_QUALITY, "0", SDL_HINT_OVERRIDE);
    SDL_Window *window = SDL_CreateWindow("GBA469", SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED, GBA_WIDTH * 3, GBA_HEIGHT * 3, SDL_WINDOW_RESIZABLE);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, -1, 0) : NULL;
    SDL_Texture *texture = NULL;
    if (renderer) {
        SDL_SetWindowMinimumSize(window, GBA_WIDTH, GBA_HEIGHT);
        if (SDL_RenderSetLogicalSize(renderer, GBA_WIDTH, GBA_HEIGHT) == 0 &&
            SDL_RenderSetIntegerScale(renderer, SDL_TRUE) == 0)
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                        SDL_TEXTUREACCESS_STREAMING, GBA_WIDTH, GBA_HEIGHT);
    }

    SDL_AudioDeviceID audio = 0;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec spec = {.freq = PLAYBACK_RATE, .format = AUDIO_S16SYS,
                              .channels = 2, .samples = 512};
        audio = SDL_OpenAudioDevice(NULL, 0, &spec, NULL, 0);
    }
    if (!audio)
        fprintf(stderr, "SDL audio unavailable: %s\n", SDL_GetError());
    bool playing = false;
    unsigned audio_phase = 0;
    bool sdl_ok = texture != NULL, core_ok = true, running = true;
    bool focused = window && (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS);
    uint16_t pressed = 0;
    uint64_t frequency = SDL_GetPerformanceFrequency();
    uint64_t start = SDL_GetPerformanceCounter();
    double deadline = (double)start;
    for (unsigned long i = 0; sdl_ok && (!limit || i < limit); ++i) {
        uint64_t frame_start = SDL_GetPerformanceCounter();
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT)
                running = false;
            else if (event.type == SDL_WINDOWEVENT) {
                if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                    focused = false;
                    pressed = 0;
                } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                    focused = true;
                }
            } else if (focused && event.type == SDL_KEYDOWN && !event.key.repeat) {
                pressed |= button(event.key.keysym.scancode);
            } else if (event.type == SDL_KEYUP) {
                pressed &= (uint16_t)~button(event.key.keysym.scancode);
            }
        }
        if (!running)
            break;
        gba_set_buttons(gba, pressed);
        core_ok = run_frame(gba);
        if (!core_ok)
            break;
        if (audio) {
            int16_t samples[2048];
            size_t count = gba_read_audio(gba, samples, 1024);
            count = playback_samples(samples, count, &audio_phase);
            unsigned queued = SDL_GetQueuedAudioSize(audio);
            if (playing) {
                stats->audio_monitored = true;
                if (!queued) {
                    ++stats->queue_empty_events;
                    SDL_PauseAudioDevice(audio, 1);
                    playing = false;
                }
            }
            if (queued + count * 4 <= 16384 &&
                SDL_QueueAudio(audio, samples, (uint32_t)(count * 4)) != 0) {
                fprintf(stderr, "SDL audio queue: %s\n", SDL_GetError());
                SDL_CloseAudioDevice(audio);
                audio = 0;
            }
            if (audio && !playing && SDL_GetQueuedAudioSize(audio) >= 8192) {
                SDL_PauseAudioDevice(audio, 0);
                playing = true;
            }
        }
        sdl_ok = SDL_UpdateTexture(texture, NULL, gba_framebuffer(gba),
                                   GBA_WIDTH * (int)sizeof(uint32_t)) == 0 &&
                 SDL_RenderClear(renderer) == 0 &&
                 SDL_RenderCopy(renderer, texture, NULL, NULL) == 0;
        if (sdl_ok) {
            SDL_RenderPresent(renderer);
            record_work(stats, (SDL_GetPerformanceCounter() - frame_start) * 1000.0 / frequency);
            pace(&deadline, frequency, stats);
        }
    }
    stats->elapsed = (double)(SDL_GetPerformanceCounter() - start) / frequency;
    if (audio)
        SDL_CloseAudioDevice(audio);
    if (!sdl_ok)
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
    if (texture)
        SDL_DestroyTexture(texture);
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (window)
        SDL_DestroyWindow(window);
    SDL_Quit();
    return sdl_ok && core_ok;
}

static bool save_type(const char *name, GbaSaveType *type)
{
    static const char *const names[] = {
        "auto", "none", "sram", "flash64", "flash128", "eeprom512", "eeprom8k"
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        if (!strcmp(name, names[i])) {
            *type = (GbaSaveType)i;
            return true;
        }
    }
    return false;
}

static char *save_path(const char *rom)
{
    const char *base = strrchr(rom, '/');
    base = base ? base + 1 : rom;
    const char *extension = strrchr(base, '.');
    size_t stem = extension && extension != base ? (size_t)(extension - rom) : strlen(rom);
    if (stem > SIZE_MAX - 5)
        return NULL;
    char *path = malloc(stem + 5);
    if (path) {
        memcpy(path, rom, stem);
        memcpy(path + stem, ".sav", 5);
        if (!strcmp(path, rom)) {
            free(path);
            return NULL;
        }
    }
    return path;
}

static int lock_save(const char *path)
{
    size_t length = strlen(path);
    char *lock_path = length <= SIZE_MAX - 6 ? malloc(length + 6) : NULL;
    if (!lock_path) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(lock_path, path, length);
    memcpy(lock_path + length, ".lock", 6);
    int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    int error = errno;
    free(lock_path);
    if (fd >= 0) {
        struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET};
        if (fcntl(fd, F_SETLK, &lock) == 0)
            return fd;
        error = errno;
        close(fd);
    }
    errno = error;
    return -1;
}

int main(int argc, char **argv)
{
    bool headless = false;
    unsigned long frames = 0;
    const char *path = NULL, *bios = NULL;
    GbaSaveType type = GBA_SAVE_AUTO;
    bool has_override = false;
    Stats stats = {0};
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--headless") == 0 && !headless) {
            headless = true;
        } else if (strcmp(argv[i], "--frames") == 0 && !frames && i + 1 < argc) {
            const char *count = argv[++i];
            char *end;
            errno = 0;
            frames = strtoul(count, &end, 10);
            if (*count < '0' || *count > '9' || *end || errno || !frames)
                goto usage;
        } else if (!bios && !strcmp(argv[i], "--bios") && i + 1 < argc) {
            bios = argv[++i];
        } else if (!has_override && !strcmp(argv[i], "--save-type") && i + 1 < argc) {
            has_override = save_type(argv[++i], &type);
            if (!has_override)
                goto usage;
        } else if (!stats.enabled && !strcmp(argv[i], "--stats")) {
            stats.enabled = true;
        } else if (!path && argv[i][0] != '-') {
            path = argv[i];
        } else {
            goto usage;
        }
    }
    if (!path || (headless && !frames))
        goto usage;

    Gba *gba = gba_create();
    if (!gba) {
        fputs("Out of memory\n", stderr);
        return EXIT_FAILURE;
    }
    char *save = NULL;
    int lock = -1;
    bool ok = false;
    gba_set_save_type(gba, type);
    if (bios && !gba_load_bios(gba, bios)) {
        fprintf(stderr, "Cannot load BIOS %s (expected exactly 16384 bytes)\n", bios);
        goto done;
    }
    if (!gba_load_file(gba, path)) {
        fprintf(stderr, "Cannot load %s (expected a readable 192-byte to 32-MiB ROM)\n", path);
        goto done;
    }
    if (gba_has_save(gba)) {
        save = save_path(path);
        if (!save) {
            fprintf(stderr, "Cannot use adjacent save for %s\n", path);
            goto done;
        }
        lock = lock_save(save);
        if (lock < 0) {
            if (errno == EAGAIN || errno == EACCES)
                fprintf(stderr, "Cannot lock save %s (another instance may be using it): %s\n",
                        save, strerror(errno));
            else
                fprintf(stderr, "Cannot lock save %s: %s\n", save, strerror(errno));
            goto done;
        }
        if (!gba_load_save(gba, save)) {
            fprintf(stderr, "Cannot load save %s\n", save);
            goto done;
        }
    }
    if (headless) {
        ok = true;
        uint64_t frequency = SDL_GetPerformanceFrequency(), start = SDL_GetPerformanceCounter();
        for (unsigned long i = 0; i < frames && ok; ++i) {
            uint64_t frame_start = SDL_GetPerformanceCounter();
            ok = run_frame(gba);
            if (ok)
                record_work(&stats, (SDL_GetPerformanceCounter() - frame_start) * 1000.0 / frequency);
        }
        stats.elapsed = (double)(SDL_GetPerformanceCounter() - start) / frequency;
        if (ok)
            printf("Ran %lu frames\n", frames);
    } else {
        ok = desktop(gba, frames, &stats);
    }
    if (ok && save && !gba_flush_save(gba, save)) {
        fprintf(stderr, "Cannot write save %s\n", save);
        ok = false;
    }

done:
    if (lock >= 0)
        close(lock);
    if (stats.enabled)
        print_stats(&stats);
    free(stats.work);
    free(save);
    gba_destroy(gba);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;

usage:
    fprintf(stderr, "Usage: %s [--bios PATH] [--save-type TYPE] [--stats] [--headless] [--frames N] ROM.gba\n", argv[0]);
    return EXIT_FAILURE;
}
