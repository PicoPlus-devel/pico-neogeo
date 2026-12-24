/*
 * The samples' block cache: see ng_vcache.h.
 *
 * Tables (in the memory given, PSRAM on the board; they are read on a
 * block's entry and fill only): each block's slot, or ABSENT / QUEUED (asked
 * for, or being read); each slot's block; each slot's reference bit. A slot
 * is given up by the clock: the hand passes the slots, clearing reference
 * bits, and takes the first one not referenced since its last pass, not in a
 * user's hands (pin[]) and not being read.
 */
#include "ng_vcache.h"
#include "ng_port.h"

#include <string.h>

#define ABSENT 0xffffu
#define QUEUED 0xfffeu
#define NONE 0xffffffffu
#define QCAP 64u /* blocks waiting */
#define USERS 7
#define AHEAD 2 /* blocks asked for ahead of the one entered */

static struct
{
    uint8_t *mem;
    uint32_t slots, blocks, va_blocks, vb_base, vb_blocks;
    uint16_t *slot_of;  /* [blocks] */
    uint16_t *block_of; /* [slots] (ABSENT: none) */
    uint8_t *ref;       /* [slots] */
    uint32_t hand;
    uint32_t pin[USERS];
    uint32_t missed[USERS]; /* the block each user last missed */
    uint32_t inflight, inflight_slot;
    uint16_t q[QCAP];
    uint32_t qhead, qtail; /* q[qhead % QCAP] .. q[(qtail - 1) % QCAP] */
    /* the scan's copy of the address registers */
    uint8_t areg[0x30];
    uint8_t breg[6];
    ng_vcache_stats_t st;
} vc;

uint32_t ng_vcache_waiting;

uint32_t ng_vcache_table_bytes(uint32_t va_size, uint32_t vb_size, uint32_t slots)
{
    const uint32_t blocks = (va_size + vb_size) >> NG_VBLK_SHIFT;
    return blocks * 2 + slots * 2 + slots + 8;
}

void ng_vcache_init(uint32_t va_size, uint32_t vb_size, uint8_t *mem, uint32_t slots, uint32_t preloaded,
                    void *tables)
{
    memset(&vc, 0, sizeof(vc));
    ng_vcache_waiting = 0;
    if (!mem || !tables || !slots)
        return;
    vc.va_blocks = va_size >> NG_VBLK_SHIFT;
    vc.vb_blocks = vb_size >> NG_VBLK_SHIFT;
    vc.vb_base = vc.vb_blocks ? vc.va_blocks : 0;
    vc.blocks = vc.va_blocks + vc.vb_blocks;
    vc.slots = slots;
    vc.slot_of = (uint16_t *)tables;
    vc.block_of = vc.slot_of + vc.blocks;
    vc.ref = (uint8_t *)(vc.block_of + slots);
    for (uint32_t g = 0; g < vc.blocks; g++)
        vc.slot_of[g] = g < preloaded && g < slots ? (uint16_t)g : ABSENT;
    for (uint32_t s = 0; s < slots; s++)
    {
        vc.block_of[s] = s < preloaded && s < vc.blocks ? (uint16_t)s : ABSENT;
        vc.ref[s] = 0;
    }
    for (int u = 0; u < USERS; u++)
        vc.pin[u] = vc.missed[u] = NONE;
    vc.inflight = NONE;
    vc.mem = mem;
}

int ng_vcache_on(void)
{
    return vc.mem != NULL;
}

uint32_t ng_vcache_va_blocks(void)
{
    return vc.va_blocks;
}

const ng_vcache_stats_t *ng_vcache_stats(void)
{
    return &vc.st;
}

/* --- Asking for blocks -------------------------------------------------------------- */

static void ask(uint32_t g, int first)
{
    if (g >= vc.blocks || vc.slot_of[g] != ABSENT)
        return;
    if (vc.qtail - vc.qhead >= QCAP)
    {
        vc.st.dropped++;
        return;
    }
    if (first)
        vc.q[--vc.qhead % QCAP] = (uint16_t)g;
    else
        vc.q[vc.qtail++ % QCAP] = (uint16_t)g;
    vc.slot_of[g] = QUEUED;
    vc.st.asked++;
    ng_vcache_waiting = vc.qtail - vc.qhead;
    if (vc.qtail - vc.qhead > vc.st.queue_max)
        vc.st.queue_max = vc.qtail - vc.qhead;
}

/* a sample of the region starting at byte `start`, ending at byte `end` */
static void ask_sample(uint32_t base, uint32_t nblocks, uint32_t start, uint32_t end)
{
    const uint32_t b = start >> NG_VBLK_SHIFT;
    uint32_t e = end >> NG_VBLK_SHIFT;
    if (b >= nblocks)
        return;
    if (e < b || e >= nblocks)
        e = nblocks - 1;
    ask(base + b, 1);
    for (uint32_t k = 1; k <= AHEAD && b + k <= e; k++)
        ask(base + b + k, 0);
}

/* (in SRAM: core 1 runs it each frame, see ng_fm.c's ssg_buf) */
void NG_HOT(ng_vcache_scan)(const ng_ym_log_t *log)
{
    if (!vc.mem)
        return;
    for (int i = 0; i < log->n; i++)
    {
        const uint32_t e = log->entry[i];
        const unsigned reg = NG_YM_REG(e), v = NG_YM_DATA(e);
        if (reg >= 0x100 && reg < 0x130)
        {
            const unsigned r = reg & 0xff;
            vc.areg[r] = (uint8_t)v;
            if (r == 0 && !(v & 0x80))
                for (int c = 0; c < 6; c++)
                    if (v >> c & 1)
                    {
                        const uint32_t start = (uint32_t)(vc.areg[0x18 + c] << 8 | vc.areg[0x10 + c]) << 8;
                        const uint32_t end = ((uint32_t)(vc.areg[0x28 + c] << 8 | vc.areg[0x20 + c]) << 8) + 0xff;
                        ask_sample(0, vc.va_blocks, start, end);
                    }
        }
        else if (reg >= 0x10 && reg <= 0x15)
        {
            vc.breg[reg - 0x10] = (uint8_t)v;
            if (reg == 0x10 && (v & 0x80) && !(v & 0x01))
            {
                const uint32_t start = (uint32_t)(vc.breg[3] << 8 | vc.breg[2]) << 8;
                const uint32_t end = ((uint32_t)(vc.breg[5] << 8 | vc.breg[4]) << 8) + 0xff;
                ask_sample(vc.vb_base, vc.vb_blocks ? vc.vb_blocks : vc.va_blocks, start, end);
            }
        }
    }
}

const uint8_t *ng_vcache_enter(int user, int region, uint32_t b, uint32_t end_b)
{
    const uint32_t base = region ? vc.vb_base : 0;
    const uint32_t n = region && vc.vb_blocks ? vc.vb_blocks : vc.va_blocks;
    if (!vc.mem || b >= n)
        return NULL;
    const uint32_t g = base + b;
    const uint16_t s = vc.slot_of[g];
    if (end_b < b || end_b >= n)
        end_b = n - 1;
    for (uint32_t k = 1; k <= AHEAD && b + k <= end_b; k++)
        ask(g + k, 0);
    if (s >= vc.slots)
    {
        vc.st.misses++;
        if (vc.missed[user] != g)
        {
            vc.missed[user] = g;
            vc.st.miss_runs++;
        }
        if (s == ABSENT)
            ask(g, 1);
        return NULL;
    }
    vc.ref[s] = 1;
    vc.pin[user] = g;
    return vc.mem + (size_t)s * NG_VBLK;
}

/* --- The reader --------------------------------------------------------------------- */

int32_t ng_vcache_next(void)
{
    return vc.mem && vc.qhead != vc.qtail ? (int32_t)vc.q[vc.qhead % QCAP] : -1;
}

static int pinned(uint32_t g)
{
    for (int u = 0; u < USERS; u++)
        if (vc.pin[u] == g)
            return 1;
    return 0;
}

int ng_vcache_take(uint32_t *block, uint8_t **dst)
{
    if (!vc.mem || vc.qhead == vc.qtail || vc.inflight != NONE)
        return 0;
    const uint32_t g = vc.q[vc.qhead++ % QCAP];
    ng_vcache_waiting = vc.qtail - vc.qhead;
    /* the clock: a slot not referenced since its last pass, not played */
    uint32_t s = vc.slots;
    for (uint32_t k = 0; k < 2 * vc.slots + 1; k++)
    {
        const uint32_t t = vc.hand;
        vc.hand = vc.hand + 1 == vc.slots ? 0 : vc.hand + 1;
        const uint16_t old = vc.block_of[t];
        if (old != ABSENT && pinned(old))
            continue;
        if (vc.ref[t])
        {
            vc.ref[t] = 0;
            continue;
        }
        s = t;
        break;
    }
    if (s == vc.slots)
    {
        vc.slot_of[g] = ABSENT; /* all in use (it cannot be: there are more slots than users) */
        return 0;
    }
    const uint16_t old = vc.block_of[s];
    if (old != ABSENT)
        vc.slot_of[old] = ABSENT;
    vc.block_of[s] = ABSENT;
    vc.inflight = g;
    vc.inflight_slot = s;
    *block = g;
    *dst = vc.mem + (size_t)s * NG_VBLK;
    return 1;
}

void ng_vcache_filled(uint32_t block)
{
    if (block != vc.inflight)
        return;
    const uint32_t s = vc.inflight_slot;
    vc.block_of[s] = (uint16_t)block;
    vc.slot_of[block] = (uint16_t)s;
    vc.ref[s] = 1;
    vc.inflight = NONE;
    vc.st.read++;
}

void ng_vcache_failed(uint32_t block)
{
    if (block != vc.inflight)
        return;
    vc.slot_of[block] = ABSENT; /* asked for again when it is played */
    vc.inflight = NONE;
    vc.st.failed++;
}
