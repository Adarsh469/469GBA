#include "gba.h"

#include <SDL.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
                         "unsupported instruction";
    fprintf(stderr, "%s %s at 0x%08" PRIx32, fault->thumb ? "Thumb" : "ARM",
            reason, fault->address);
    if (fault->has_opcode)
        fprintf(stderr, ", opcode 0x%0*" PRIx32, fault->thumb ? 4 : 8, fault->opcode);
    if (fault->kind == GBA_FAULT_DATA)
        fprintf(stderr, ", data address 0x%08" PRIx32, fault->data_address);
    fputc('\n', stderr);
    return false;
}

static void pace(double *deadline, uint64_t frequency)
{
    const double frame_ticks = (double)frequency * (1232 * 228) / 16777216;
    *deadline += frame_ticks;
    double now = (double)SDL_GetPerformanceCounter();
    if (*deadline + frame_ticks < now)
        *deadline = now;
    while (now < *deadline) {
        double ms = (*deadline - now) * 1000 / frequency;
        if (ms >= 1)
            SDL_Delay((uint32_t)ms);
        now = (double)SDL_GetPerformanceCounter();
    }
}

static bool desktop(Gba *gba, unsigned long limit)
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

    bool sdl_ok = texture != NULL, core_ok = true, running = true;
    bool focused = window && (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS);
    uint16_t pressed = 0;
    uint64_t frequency = SDL_GetPerformanceFrequency();
    double deadline = (double)SDL_GetPerformanceCounter();
    for (unsigned long i = 0; sdl_ok && (!limit || i < limit); ++i) {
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
        sdl_ok = SDL_UpdateTexture(texture, NULL, gba_framebuffer(gba),
                                   GBA_WIDTH * (int)sizeof(uint32_t)) == 0 &&
                 SDL_RenderClear(renderer) == 0 &&
                 SDL_RenderCopy(renderer, texture, NULL, NULL) == 0;
        if (sdl_ok) {
            SDL_RenderPresent(renderer);
            pace(&deadline, frequency);
        }
    }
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

int main(int argc, char **argv)
{
    bool headless = false;
    unsigned long frames = 0;
    const char *path = NULL;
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
    bool ok = gba_load_file(gba, path);
    if (!ok) {
        fprintf(stderr, "Cannot load %s (expected a readable 192-byte to 32-MiB ROM)\n", path);
    } else if (headless) {
        for (unsigned long i = 0; i < frames && ok; ++i)
            ok = run_frame(gba);
        if (ok)
            printf("Ran %lu frames\n", frames);
    } else {
        ok = desktop(gba, frames);
    }
    gba_destroy(gba);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;

usage:
    fprintf(stderr, "Usage: %s [--headless] [--frames N] ROM.gba\n", argv[0]);
    return EXIT_FAILURE;
}
