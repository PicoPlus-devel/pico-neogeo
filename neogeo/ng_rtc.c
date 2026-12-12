/*
 * The MVS's calendar clock: NEC's uPD4990A in serial mode (its C0-C2 pins
 * high), as MAME's upd1990a.cpp emulates it, on the 68000's time (12 MHz).
 *
 * MAME's timers (the seconds, the TP output, the data output's 1 Hz pulse)
 * are worked out when the 68000 looks: a square wave is its level when it
 * was set, the time it was set and its rate; the seconds counted up to the
 * time of each access. The 68000 writes DATA IN, CLK and STB at
 * 0x380051 and reads TP and DATA OUT in bits 6 and 7 of 0x320001.
 *
 * The test mode (command 0xf, which counts the time at 8192 Hz) only stops
 * the clock here: no BIOS is known to use it.
 */
#include "ng_internal.h"

#define CYCLES_PER_SEC 12000000ull

/* the commands (the shift register's command nibble) */
enum
{
    MODE_REGISTER_HOLD = 0,
    MODE_SHIFT,
    MODE_TIME_SET,
    MODE_TIME_READ,
    MODE_TP_64HZ,
    MODE_TP_256HZ,
    MODE_TP_2048HZ,
    MODE_TP_4096HZ,
    MODE_TP_1S_INT,
    MODE_TP_10S_INT,
    MODE_TP_30S_INT,
    MODE_TP_60S_INT,
    MODE_INT_RESET_OUTPUT,
    MODE_INT_RUN_CLOCK,
    MODE_INT_STOP_CLOCK,
    MODE_TEST
};

static ng_rtc_t *const r = &ng.rtc;

/* --- Square waves: level0 at t0, then a toggle at t0 and every 60 s / per_min --- */

static int wave_level(const ng_wave_t *w, uint64_t now)
{
    if (!w->per_min || now < w->t0)
        return w->level0;
    const uint64_t n = (now - w->t0) * w->per_min / (CYCLES_PER_SEC * 60u) + 1u;
    return w->level0 ^ (int)(n & 1u);
}

/* toggling from now (MAME's timer adjusted to fire at once), per_min 0:
 * stopped where it is */
static void wave_set(ng_wave_t *w, uint64_t now, uint32_t per_min)
{
    w->level0 = (uint8_t)wave_level(w, now);
    w->t0 = now;
    w->per_min = per_min;
}

/* --- The calendar ----------------------------------------------------------------------- */

static unsigned bcd(unsigned v)
{
    return ((v / 10u) << 4) | (v % 10u);
}

static unsigned from_bcd(unsigned v)
{
    return (v >> 4) * 10u + (v & 15u);
}

static unsigned month_days(unsigned month, unsigned year)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12)
        return 31;
    return days[month - 1] + (month == 2 && (year & 3) == 0);
}

static void advance_second(void)
{
    if (++r->sec < 60)
        return;
    r->sec = 0;
    if (++r->min < 60)
        return;
    r->min = 0;
    if (++r->hour < 24)
        return;
    r->hour = 0;
    r->wday = (uint8_t)((r->wday + 1) % 7);
    if (++r->day <= month_days(r->month, r->year))
        return;
    r->day = 1;
    if (++r->month <= 12)
        return;
    r->month = 1;
    r->year = (uint8_t)((r->year + 1) % 100);
}

/* the seconds counted up to now */
static void catch_up(uint64_t now)
{
    if (!r->running)
        return;
    while (now >= r->next_sec)
    {
        advance_second();
        r->next_sec += CYCLES_PER_SEC;
    }
}

static void clock_enable(uint64_t now)
{
    if (r->running)
        return;
    r->running = 1;
    if (r->next_sec < now) /* (MAME's timer fires at once, then each second) */
        r->next_sec = now;
    catch_up(now);
}

/* the end of a Time Set's hold: the divider's upper stages held in reset,
 * the next second comes 63/64 s after the lower stages' next step */
static void release_counter(uint64_t now)
{
    if (!r->held)
        return;
    r->held = 0;
    if (r->testmode)
        return;
    const uint64_t period = CYCLES_PER_SEC / 64u;
    r->running = 1;
    r->next_sec = now + (period - now % period) + 63u * period;
}

static void counter_to_shift(void)
{
    r->shift[0] = (uint8_t)bcd(r->sec);
    r->shift[1] = (uint8_t)bcd(r->min);
    r->shift[2] = (uint8_t)bcd(r->hour);
    r->shift[3] = (uint8_t)bcd(r->day);
    r->shift[4] = (uint8_t)((r->month << 4) | r->wday);
    r->shift[5] = (uint8_t)bcd(r->year);
}

static void shift_to_counter(void)
{
    r->sec = (uint8_t)(from_bcd(r->shift[0]) % 60u);
    r->min = (uint8_t)(from_bcd(r->shift[1]) % 60u);
    r->hour = (uint8_t)(from_bcd(r->shift[2]) % 24u);
    r->day = (uint8_t)from_bcd(r->shift[3]);
    r->month = (uint8_t)(r->shift[4] >> 4);
    r->wday = (uint8_t)((r->shift[4] & 15u) % 7u);
    r->year = (uint8_t)(from_bcd(r->shift[5]) % 100u);
}

/* --- The pins ------------------------------------------------------------------------------ */

static int data_out(uint64_t now)
{
    return r->dout_pulse ? wave_level(&r->dout, now) : r->dout.level0;
}

/* the data output, fixed (the 1 Hz pulse stopped) */
static void data_out_set(uint64_t now, int level)
{
    wave_set(&r->dout, now, 0);
    r->dout.level0 = (uint8_t)level;
    r->dout_pulse = 0;
}

static void data_out_pulse(uint64_t now)
{
    if (!r->dout_pulse)
        r->dout.per_min = 0;
    wave_set(&r->dout, now, 120); /* 1 Hz: a toggle each half second */
    r->dout_pulse = 1;
}

static void command(uint64_t now)
{
    const unsigned c = r->shift[6] & 15u;
    r->c = (uint8_t)c;
    const int was_testmode = r->testmode;
    if (c == MODE_REGISTER_HOLD || (c >= MODE_TP_64HZ && c < MODE_TEST))
    {
        if (!r->held)
            clock_enable(now);
        r->testmode = 0;
    }
    switch (c)
    {
    case MODE_REGISTER_HOLD:
        release_counter(now);
        data_out_pulse(now);
        /* 64 Hz when this ends the test mode or TP was never set */
        if (was_testmode || !r->tp.per_min)
            wave_set(&r->tp, now, 128u * 60u);
        break;
    case MODE_SHIFT:
        if (r->held)
            release_counter(now);
        else if (!r->testmode)
            clock_enable(now);
        data_out_set(now, r->shift[0] & 1);
        if (r->testmode)
            wave_set(&r->tp, now, 64u * 60u);
        break;
    case MODE_TIME_SET:
        r->running = 0;
        r->held = 1;
        data_out_set(now, r->shift[0] & 1);
        shift_to_counter();
        if (r->testmode)
        {
            wave_set(&r->tp, now, 0);
            r->tp.level0 = 0;
        }
        break;
    case MODE_TIME_READ:
        if (r->held)
            release_counter(now);
        else if (!r->testmode)
            clock_enable(now);
        counter_to_shift();
        data_out_pulse(now);
        if (r->testmode)
            wave_set(&r->tp, now, 64u * 60u);
        break;
    case MODE_TP_64HZ:
    case MODE_TP_256HZ:
    case MODE_TP_2048HZ:
    case MODE_TP_4096HZ:
    {
        static const uint32_t hz[4] = {64, 256, 2048, 4096};
        wave_set(&r->tp, now, hz[c - MODE_TP_64HZ] * 2u * 60u);
        break;
    }
    case MODE_TP_1S_INT:
    case MODE_TP_10S_INT:
    case MODE_TP_30S_INT:
    case MODE_TP_60S_INT:
    {
        /* a toggle each half interval */
        static const uint32_t per_min[4] = {120, 12, 4, 2};
        wave_set(&r->tp, now, per_min[c - MODE_TP_1S_INT]);
        break;
    }
    case MODE_TEST:
        r->running = 0;
        if (r->dout_pulse)
            data_out_set(now, data_out(now));
        r->testmode = 1;
        break;
    default:
        break;
    }
}

void ng_rtc_write(unsigned v)
{
    const uint64_t now = ng_now();
    catch_up(now);
    const int din = v & 1, clk = (v >> 1) & 1, stb = (v >> 2) & 1;
    r->din = (uint8_t)din;
    if (!r->clk && clk)
    {
        /* the command register is always clocked; the data shifted in is
         * the bit it shifts out */
        const int in = r->shift[6] & 1;
        r->shift[6] = (uint8_t)((r->shift[6] >> 1) | (din << 3));
        if (r->c == MODE_SHIFT)
        {
            for (int i = 0; i < 6; i++)
            {
                r->shift[i] >>= 1;
                if (i == 5)
                    r->shift[i] |= (uint8_t)(in << 7);
                else
                    r->shift[i] |= (uint8_t)((r->shift[i + 1] << 7) & 0x80);
            }
            data_out_set(now, r->shift[0] & 1);
        }
    }
    r->clk = (uint8_t)clk;
    if (!r->stb && stb)
        command(now);
    r->stb = (uint8_t)stb;
}

/* TP in bit 6, DATA OUT in bit 7 (OE is high) */
unsigned ng_rtc_read(void)
{
    const uint64_t now = ng_now();
    return (unsigned)(wave_level(&r->tp, now) << 6) | (unsigned)(data_out(now) << 7);
}

void ng_rtc_set_time(int year, int month, int day, int wday, int hour, int min, int sec)
{
    r->year = (uint8_t)(year % 100);
    r->month = (uint8_t)month;
    r->day = (uint8_t)day;
    r->wday = (uint8_t)(wday % 7);
    r->hour = (uint8_t)hour;
    r->min = (uint8_t)min;
    r->sec = (uint8_t)sec;
}

void ng_rtc_get_time(int *year, int *month, int *day, int *wday, int *hour, int *min, int *sec)
{
    catch_up(ng_now());
    *year = 2000 + r->year;
    *month = r->month;
    *day = r->day;
    *wday = r->wday;
    *hour = r->hour;
    *min = r->min;
    *sec = r->sec;
}

/* at power on: the clock running from now, TP never set (low), the
 * registers clear; the time is kept (ng_rtc_set_time) */
void ng_rtc_power_on(void)
{
    const uint64_t now = ng_now();
    memset(r->shift, 0, sizeof(r->shift));
    r->c = 0;
    r->clk = r->stb = r->din = 0;
    r->testmode = r->held = 0;
    memset(&r->tp, 0, sizeof(r->tp));
    memset(&r->dout, 0, sizeof(r->dout));
    r->dout_pulse = 0;
    r->running = 1;
    r->next_sec = now + CYCLES_PER_SEC;
}
