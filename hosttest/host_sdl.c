/*
 * Live SDL2 front end for the host harness (ng_host --live), adapted from
 * pico-cps1's (which took it from pico-1943 and pico-galagino).
 *
 * Shows each frame in a window, plays the sound and reads the keyboard and
 * up to two game controllers, so a game can be watched, heard and played on
 * the desktop. ng_host.c stays in charge of the emulation; this file only
 * moves pixels, samples and button states, and paces the loop to real time.
 *
 * Pacing follows the audio clock: after each frame the loop waits until no
 * more than three frames of audio are queued, so the emulation runs exactly
 * as fast as the output plays the samples each frame makes. The wait never
 * exceeds one frame period, so a stalled output cannot slow the game down.
 * Without an audio output a timer on the frame period does the same job.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>

#include "host_sdl.h"

static int W, H;
static char title_name[64];

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static SDL_AudioDeviceID adev;
static SDL_GameController *pads[2];
static int have_frame;

static uint32_t frame_period_us;
static uint64_t next_tick;
static uint32_t chunk_bytes; /* size of the last queued frame of audio */
static int paused;
static int fast_forward;
static int title_dirty = 1;
static int last_frame = -1;
static uint32_t fps_t0, fps_frames;
static double fps;

/* LeakSanitizer: the OpenGL driver SDL's renderer loads (Mesa, LLVM) and the
 * sound and desktop libraries keep allocations until exit. Not the harness's,
 * and they would make every live run exit with an error. */
const char *__lsan_default_suppressions(void)
{
    return "leak:libSDL2\nleak:libLLVM\nleak:libGL\nleak:libEGL\nleak:libgallium\nleak:libpulse\nleak:libdbus\n"
           "leak:libX11\nleak:libwayland\nleak:libudev\n";
}

static void open_pad(int index)
{
    if (!SDL_IsGameController(index))
        return;
    for (int p = 0; p < 2; p++)
        if (!pads[p])
        {
            pads[p] = SDL_GameControllerOpen(index);
            if (pads[p])
                printf("LIVE: player %d: %s\n", p + 1, SDL_GameControllerName(pads[p]));
            return;
        }
}

int hsdl_init(int w, int h, int scale, uint32_t audio_rate, uint32_t frame_us, const char *name)
{
    W = w;
    H = h;
    snprintf(title_name, sizeof(title_name), "%s", name);
    frame_period_us = frame_us ? frame_us : 16667;

    /* the controllers' face buttons by position, not by their labels: the
     * Neo-Geo's A, B, C and D on the left, bottom, top and right buttons, as
     * on the board */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    if (SDL_Init(SDL_INIT_VIDEO) != 0)
    {
        fprintf(stderr, "LIVE: SDL video init failed: %s\n", SDL_GetError());
        return 0;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0"); /* nearest neighbour */
    if (scale < 1)
        scale = 1;
    win = SDL_CreateWindow("ng_host", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, W * scale, H * scale,
                           SDL_WINDOW_RESIZABLE);
    if (!win)
    {
        fprintf(stderr, "LIVE: cannot open a window: %s\n", SDL_GetError());
        return 0;
    }
    /* No PRESENTVSYNC: the audio clock paces the loop, a display vsync would
     * fight it. */
    ren = SDL_CreateRenderer(win, -1, 0);
    if (!ren)
    {
        fprintf(stderr, "LIVE: cannot create a renderer: %s\n", SDL_GetError());
        return 0;
    }
    SDL_RenderSetLogicalSize(ren, W, H);
    SDL_RenderSetIntegerScale(ren, SDL_TRUE);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING, W, H);
    if (!tex)
    {
        fprintf(stderr, "LIVE: cannot create a texture: %s\n", SDL_GetError());
        return 0;
    }

    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
        fprintf(stderr, "LIVE: no game controllers (%s)\n", SDL_GetError());
    /* the controllers already connected come as SDL_CONTROLLERDEVICEADDED
     * events too (hsdl_poll()) */

    if (audio_rate)
    {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
            fprintf(stderr, "LIVE: no audio (%s), pacing on a timer\n", SDL_GetError());
        else
        {
            SDL_AudioSpec want, have;
            memset(&want, 0, sizeof(want));
            want.freq = (int)audio_rate;
            want.format = AUDIO_S16SYS;
            want.channels = 2;
            want.samples = 512;
            adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
            if (!adev)
                fprintf(stderr, "LIVE: cannot open audio output (%s), pacing on a timer\n", SDL_GetError());
            else
                SDL_PauseAudioDevice(adev, 0);
        }
    }

    printf("LIVE: video %s, audio %s, window %dx%d\n", SDL_GetCurrentVideoDriver(),
           adev ? SDL_GetCurrentAudioDriver() : "off", W * scale, H * scale);
    printf("LIVE: keyboard  arrows = joystick  Z X C V = A B C D  Enter or 1 = Start  Backspace or 5 = Select\n"
           "LIVE: controller  d-pad or left stick, left/bottom/top/right button = A/B/C/D, Start, Back = Select\n"
           "LIVE: keys  Space = pause  N = step  Tab = fast-forward (hold)  F3 = reset  F12 = save picture"
           "  Esc = quit\n");
    fflush(stdout);
    return 1;
}

void hsdl_quit(void)
{
    for (int p = 0; p < 2; p++)
        if (pads[p])
            SDL_GameControllerClose(pads[p]);
    pads[0] = pads[1] = NULL;
    if (adev)
        SDL_CloseAudioDevice(adev);
    if (tex)
        SDL_DestroyTexture(tex);
    if (ren)
        SDL_DestroyRenderer(ren);
    if (win)
        SDL_DestroyWindow(win);
    adev = 0;
    tex = NULL;
    ren = NULL;
    win = NULL;
    SDL_Quit();
}

void hsdl_redraw(void)
{
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    if (have_frame)
        SDL_RenderCopy(ren, tex, NULL, NULL);
    SDL_RenderPresent(ren);
}

void hsdl_present(const uint32_t *px)
{
    SDL_UpdateTexture(tex, NULL, px, W * (int)sizeof(uint32_t));
    have_frame = 1;
    hsdl_redraw();
}

void hsdl_audio(const int16_t *buf, int n)
{
    if (!adev || paused || fast_forward || n <= 0)
        return;
    chunk_bytes = (uint32_t)n * 2 * sizeof(int16_t);
    if (SDL_GetQueuedAudioSize(adev) > 8 * chunk_bytes)
        return; /* output stalled: drop, see hsdl_pace() */
    SDL_QueueAudio(adev, buf, chunk_bytes);
}

static uint32_t keyboard_pad(void)
{
    static const struct
    {
        SDL_Scancode key;
        uint32_t bit;
    } map[] = {
        {SDL_SCANCODE_UP, HSDL_UP},         {SDL_SCANCODE_DOWN, HSDL_DOWN},       {SDL_SCANCODE_LEFT, HSDL_LEFT},
        {SDL_SCANCODE_RIGHT, HSDL_RIGHT},   {SDL_SCANCODE_Z, HSDL_A},             {SDL_SCANCODE_X, HSDL_B},
        {SDL_SCANCODE_C, HSDL_C},           {SDL_SCANCODE_V, HSDL_D},             {SDL_SCANCODE_RETURN, HSDL_START},
        {SDL_SCANCODE_1, HSDL_START},       {SDL_SCANCODE_BACKSPACE, HSDL_SELECT}, {SDL_SCANCODE_5, HSDL_SELECT},
        {SDL_SCANCODE_F2, HSDL_TEST},       {SDL_SCANCODE_9, HSDL_SERVICE},
    };
    const Uint8 *ks = SDL_GetKeyboardState(NULL);
    uint32_t pad = 0;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (ks[map[i].key])
            pad |= map[i].bit;
    return pad;
}

static uint32_t controller_pad(SDL_GameController *c)
{
    static const struct
    {
        SDL_GameControllerButton button;
        uint32_t bit;
    } map[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, HSDL_UP},       {SDL_CONTROLLER_BUTTON_DPAD_DOWN, HSDL_DOWN},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, HSDL_LEFT},   {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, HSDL_RIGHT},
        {SDL_CONTROLLER_BUTTON_X, HSDL_A},              {SDL_CONTROLLER_BUTTON_A, HSDL_B},
        {SDL_CONTROLLER_BUTTON_Y, HSDL_C},              {SDL_CONTROLLER_BUTTON_B, HSDL_D},
        {SDL_CONTROLLER_BUTTON_START, HSDL_START},      {SDL_CONTROLLER_BUTTON_BACK, HSDL_SELECT},
    };
    if (!c)
        return 0;
    uint32_t pad = 0;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (SDL_GameControllerGetButton(c, map[i].button))
            pad |= map[i].bit;
    /* the left stick as the joystick */
    const int dead = 16000;
    const int x = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
    const int y = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
    if (x < -dead)
        pad |= HSDL_LEFT;
    if (x > dead)
        pad |= HSDL_RIGHT;
    if (y < -dead)
        pad |= HSDL_UP;
    if (y > dead)
        pad |= HSDL_DOWN;
    return pad;
}

uint32_t hsdl_poll(int *events, uint32_t *pad2)
{
    SDL_Event e;
    while (SDL_PollEvent(&e))
    {
        if (e.type == SDL_QUIT)
            *events |= HSDL_EV_QUIT;
        else if (e.type == SDL_CONTROLLERDEVICEADDED)
            open_pad(e.cdevice.which);
        else if (e.type == SDL_CONTROLLERDEVICEREMOVED)
        {
            for (int p = 0; p < 2; p++)
                if (pads[p] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[p])) == e.cdevice.which)
                {
                    printf("LIVE: player %d's controller removed\n", p + 1);
                    SDL_GameControllerClose(pads[p]);
                    pads[p] = NULL;
                }
        }
        else if (e.type == SDL_KEYDOWN)
        {
            const int repeat = e.key.repeat;
            switch (e.key.keysym.scancode)
            {
            case SDL_SCANCODE_ESCAPE:
                *events |= HSDL_EV_QUIT;
                break;
            case SDL_SCANCODE_SPACE:
                if (repeat)
                    break;
                paused = !paused;
                title_dirty = 1;
                if (paused && adev)
                    SDL_ClearQueuedAudio(adev);
                next_tick = 0;
                break;
            case SDL_SCANCODE_N: /* held: keeps stepping */
                if (paused)
                    *events |= HSDL_EV_STEP;
                break;
            case SDL_SCANCODE_F3:
                if (!repeat)
                    *events |= HSDL_EV_RESET;
                break;
            case SDL_SCANCODE_F12:
                if (!repeat)
                    *events |= HSDL_EV_DUMP;
                break;
            default:
                break;
            }
        }
        else if (e.type == SDL_WINDOWEVENT)
        {
            if (e.window.event == SDL_WINDOWEVENT_EXPOSED || e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
                hsdl_redraw();
        }
    }
    const int ff = SDL_GetKeyboardState(NULL)[SDL_SCANCODE_TAB] != 0;
    if (ff != fast_forward)
    {
        fast_forward = ff;
        title_dirty = 1;
        next_tick = 0;
        if (ff && adev)
            SDL_ClearQueuedAudio(adev);
    }
    *pad2 = controller_pad(pads[1]);
    return keyboard_pad() | controller_pad(pads[0]);
}

int hsdl_paused(void)
{
    return paused;
}

void hsdl_idle(void)
{
    SDL_Delay(15);
}

void hsdl_pace(void)
{
    if (paused || fast_forward)
        return;
    const uint64_t freq = SDL_GetPerformanceFrequency();
    const uint64_t period = freq * frame_period_us / 1000000u;
    uint64_t now = SDL_GetPerformanceCounter();
    if (!next_tick || now > next_tick + 4 * period)
        next_tick = now; /* start, or resync after a stall */
    next_tick += period;
    if (adev && chunk_bytes)
    {
        /* Keep ~3 frames (~50 ms) queued. A healthy output drains one frame
         * of audio per frame period, and each frame that paces on it
         * re-anchors the schedule, so the audio clock rules. The WSLg
         * PulseAudio sink sometimes stalls for seconds: then the wait gives
         * up one period past the schedule, which keeps the game at full
         * speed (hsdl_audio stops queueing at 8 frames, so latency stays
         * bounded and the sound comes back within a few frames once it
         * resumes). */
        const uint32_t limit = 3 * chunk_bytes;
        const uint64_t deadline = next_tick + period;
        while (SDL_GetQueuedAudioSize(adev) > limit)
        {
            if ((now = SDL_GetPerformanceCounter()) >= deadline)
                break;
            SDL_Delay(1);
        }
        if (now < deadline)
            next_tick = now;
        return;
    }
    while ((now = SDL_GetPerformanceCounter()) < next_tick)
    {
        const uint64_t ms = (next_tick - now) * 1000u / freq;
        SDL_Delay(ms > 1 ? (uint32_t)(ms - 1) : 0);
    }
}

void hsdl_status(int frame)
{
    const uint32_t t = SDL_GetTicks();
    if (frame != last_frame)
    {
        if (paused)
            title_dirty = 1; /* show every single step */
        last_frame = frame;
        fps_frames++;
    }
    if (!fps_t0)
        fps_t0 = t;
    if (t - fps_t0 >= 1000)
    {
        fps = fps_frames * 1000.0 / (double)(t - fps_t0);
        fps_frames = 0;
        fps_t0 = t;
        title_dirty = 1;
    }
    if (!title_dirty)
        return;
    title_dirty = 0;
    char buf[256];
    snprintf(buf, sizeof(buf), "ng_host | %s | frame %d | %.1f fps%s", title_name, frame, fps,
             paused         ? " | PAUSED (N = step)"
             : fast_forward ? " | FAST-FORWARD"
                            : "");
    SDL_SetWindowTitle(win, buf);
}
