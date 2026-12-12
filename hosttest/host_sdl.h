/*
 * Live SDL2 front end for the host harness (ng_host --live, see ng_host.c).
 *
 * Free of the core's headers: host_sdl.c only sees plain pixels, samples
 * and pad masks; ng_host.c turns the masks into the machine's inputs.
 */
#ifndef HOST_SDL_H
#define HOST_SDL_H

#include <stdint.h>

/* Event bits returned by hsdl_poll() */
#define HSDL_EV_QUIT (1 << 0)  /* Esc or window close */
#define HSDL_EV_DUMP (1 << 1)  /* F12: save the picture on screen */
#define HSDL_EV_STEP (1 << 2)  /* N while paused: run one frame */
#define HSDL_EV_RESET (1 << 3) /* F3: the console's reset button */

/* A player's pad: the joystick and the four buttons in the Neo-Geo's order,
 * then Start and Select (the MVS's coin), the test button and the service
 * coin */
#define HSDL_UP 0x001
#define HSDL_DOWN 0x002
#define HSDL_LEFT 0x004
#define HSDL_RIGHT 0x008
#define HSDL_A 0x010
#define HSDL_B 0x020
#define HSDL_C 0x040
#define HSDL_D 0x080
#define HSDL_START 0x100
#define HSDL_SELECT 0x200
#define HSDL_TEST 0x400    /* F2: the MVS's test button */
#define HSDL_SERVICE 0x800 /* 9: the MVS's service coin */

/* Opens a window for a w x h picture, `scale` times enlarged, and, when
 * audio_rate is not 0, a stereo 16-bit output at that rate. frame_us is the
 * frame period, used for pacing when there is no audio output. `name` goes
 * into the window's title. Returns 0 if the window cannot be created. */
int hsdl_init(int w, int h, int scale, uint32_t audio_rate, uint32_t frame_us, const char *name);
void hsdl_quit(void);

/* One frame of w x h XRGB8888 pixels */
void hsdl_present(const uint32_t *px);
void hsdl_redraw(void);

/* Queue one frame of audio: n stereo samples, interleaved. Dropped while
 * paused or fast-forwarding, and while the output is stalled. */
void hsdl_audio(const int16_t *buf, int n);

/* Pump SDL events. Returns player 1's pad (the keyboard and the first game
 * controller), sets *pad2 to player 2's (the second game controller), and
 * ORs HSDL_EV_* bits into *events. */
uint32_t hsdl_poll(int *events, uint32_t *pad2);
int hsdl_paused(void);
void hsdl_idle(void); /* short sleep for the pause loop */

/* Wait until the next frame is due: on the audio queue when there is an
 * audio output, else on a timer. Returns at once while fast-forwarding. */
void hsdl_pace(void);

/* Refresh the window title (the frame and the measured frame rate) about
 * once a second, or at once when the state changes. */
void hsdl_status(int frame);

#endif
