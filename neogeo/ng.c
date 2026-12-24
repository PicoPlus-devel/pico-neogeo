/*
 * The Neo-Geo AES: the 68000's memory map and I/O, the interrupts, the Z80
 * with its banking and the sound latches, and the frame (ng.h).
 *
 * The 68000 runs in slices between the frame's events (its vblank
 * interrupt, the raster timer's reload and expiry, the auto-animation's
 * tick, the frame's end). The drawing follows it lazily: before a write
 * that changes the picture, the lines started since the last one are drawn
 * (ng_video_sync). The Z80 follows it the same way: before the 68000 writes
 * a sound command or reads the Z80's reply, the Z80 catches up to the
 * 68000's time (sound_sync), and at the frame's end. So both see each
 * other's writes in order, to the instruction, as MAME's perfect quantum
 * after a sound command makes them.
 *
 * The memory map and the I/O are MAME's aes_state (neogeo.cpp), or with
 * ng_rom_t.mvs its MVS (mvs_led_state, the game sets' MV-1 with one slot and
 * a memory card): the coins, the DIP switches, the test button, the backup
 * RAM, the calendar clock (ng_rtc.c), the watchdog, and the BIOS's fix
 * tiles and Z80 program until the BIOS switches to the cartridge's.
 */
#include "ng_internal.h"
#include "miniz.h" /* ng_state_crc */

#include "musashi/m68k.h"

ng_t ng;
uint32_t ng_prof[4];
ng_page_t ng_rd[256];
ng_wpage_t ng_wr[256];
const uint16_t *ng_fetch_page[NG_FETCH_PAGES];

/* --- The 68000's pages ------------------------------------------------------ */

/* the program's word at byte offset off, mirrored to its size */
static const uint16_t *p_at(uint32_t off, uint32_t size)
{
    return &ng.rom.p[(off % size) >> 1];
}

static uint32_t first_mb(void)
{
    return ng.rom.p_size < 0x100000u ? ng.rom.p_size : 0x100000u;
}

static void map_rd(int pg, const uint16_t *ptr, uint32_t mask, uint32_t lo)
{
    ng_rd[pg].ptr = ptr;
    ng_rd[pg].mask = mask;
    ng_rd[pg].lo = lo;
    ng_rd[pg].span = 0x10000u - lo;
}

/* the program's first MB at 0x000000, the vectors at 0-0x7f the BIOS's
 * until the game switches them (REG_SWPROM) */
static void map_vectors(void)
{
    ng_rd[0].lo = (ng.latch & NG_LATCH_CART_VECTORS) ? 0 : 0x80;
    ng_rd[0].span = 0x10000u - ng_rd[0].lo;
}

/* on every switch of the program's bank (Metal Slug 2 switches several
 * times a frame), so in SRAM, and without a division when the bank lies
 * whole in the program (always, but for a size that is no multiple of 1 MB) */
static void NG_HOT(map_bank)(void)
{
    if (ng.bank_base + 0x100000u <= ng.rom.p_size)
    {
        const uint16_t *base = &ng.rom.p[ng.bank_base >> 1];
        for (int i = 0; i < 16; i++)
        {
            ng_rd[0x20 + i].ptr = base + ((uint32_t)i << 15);
            ng_rd[0x20 + i].mask = 0xffff;
            ng_rd[0x20 + i].lo = 0;
            ng_rd[0x20 + i].span = 0x10000u;
        }
        for (int i = 0; i < 0x100; i++)
            ng_fetch_page[0x200 + i] = base + ((uint32_t)i << 11);
    }
    else
    {
        for (int i = 0; i < 16; i++)
        {
            const uint32_t off = ng.bank_base + ((uint32_t)i << 16);
            map_rd(0x20 + i, p_at(off, ng.rom.p_size) - 0, 0xffff, 0);
        }
        for (int i = 0x200; i < 0x300; i++)
            ng_fetch_page[i] = p_at(ng.bank_base + ((uint32_t)(i - 0x200) << 12), ng.rom.p_size);
    }
    if (ng.rom.prot)
        ng_prot_pages();
}

/* A protection chip's bank: any even offset (the SMA's are 2 KB steps),
 * the window kept inside the program */
void ng_set_bank_base(uint32_t base)
{
    base &= ~1u;
    if (base + 0x100000u > ng.rom.p_size)
        base = ng.rom.p_size > 0x100000u ? ng.rom.p_size - 0x100000u : 0;
    if (base != ng.bank_base)
    {
        ng.bank_base = base;
        map_bank();
    }
}

static void map_palette(void)
{
    const uint16_t *pal = &ng.pal[(ng.latch & NG_LATCH_PALBANK) ? 0x1000 : 0];
    for (int pg = 0x40; pg < 0x80; pg++)
        map_rd(pg, pal, 0x1fff, 0);
}

/* the CD's fetches past the program's RAM (0x200000-0x2fffff): nothing there */
static const uint16_t no_code[0x800] = {0};

/* The CD: the program's RAM at 0x000000-0x1fffff (0x100000-0x10ffff ng.ram),
 * the vectors the BIOS's until REG_SWPROM, the palette, the BIOS (512 KB)
 * at 0xc00000; the rest on the slow side */
static void map_pages_cd(void)
{
    memset(ng_rd, 0, sizeof(ng_rd));
    memset(ng_wr, 0, sizeof(ng_wr));
    for (int pg = 0; pg < 0x20; pg++)
    {
        uint16_t *p = ng_cd_prg((uint32_t)pg << 16);
        map_rd(pg, p, 0xffff, 0);
        ng_wr[pg].ptr = p;
        ng_wr[pg].mask = 0xffff;
        ng_wr[pg].lo = 0;
        ng_wr[pg].span = 0x10000;
    }
    map_vectors();
    for (int pg = 0xc0; pg < 0xd0; pg++)
        map_rd(pg, ng.rom.bios, 0x7ffff, 0);
    map_palette();
    for (int i = 0; i < 0x200; i++)
        ng_fetch_page[i] = ng_cd_prg((uint32_t)i << 12);
    for (int i = 0x200; i < 0x300; i++)
        ng_fetch_page[i] = no_code;
}

static void map_pages(void)
{
    if (ng.rom.cd)
    {
        map_pages_cd();
        return;
    }
    memset(ng_rd, 0, sizeof(ng_rd));
    memset(ng_wr, 0, sizeof(ng_wr));
    for (int pg = 0; pg < 16; pg++)
        map_rd(pg, p_at((uint32_t)pg << 16, first_mb()), 0xffff, 0);
    map_vectors();
    for (int pg = 0x10; pg < 0x20; pg++)
    {
        map_rd(pg, ng.ram, 0xffff, 0);
        ng_wr[pg].ptr = ng.ram;
        ng_wr[pg].mask = 0xffff;
        ng_wr[pg].lo = 0;
        ng_wr[pg].span = 0x10000;
    }
    for (int pg = 0xc0; pg < 0xd0; pg++)
        map_rd(pg, ng.rom.bios, 0x1ffff, 0);
    /* the MVS's backup RAM: read here, written on the slow side (its lock) */
    if (ng.rom.mvs)
        for (int pg = 0xd0; pg < 0xe0; pg++)
            map_rd(pg, ng.backup, 0xffff, 0);
    map_palette();
    for (int i = 0; i < 0x100; i++)
        ng_fetch_page[i] = p_at((uint32_t)i << 12, first_mb());
    for (int i = 0x100; i < 0x200; i++)
        ng_fetch_page[i] = &ng.ram[((i & 0xf) << 12) >> 1];
    map_bank();
}

/* the fix layer's tiles: the MVS BIOS's (sfix) until it switches to the
 * cartridge's (REG_CRTFIX), as the Z80's program (zmap()) */
static int bios_side(void)
{
    return ng.rom.mvs && !(ng.latch & NG_LATCH_CART_FIX);
}

static void map_fix(void)
{
    if (bios_side() && ng.rom.sfix)
    {
        ng.fix = ng.rom.sfix;
        ng.fix_mask = 0x20000u - 1;
    }
    else
    {
        ng.fix = ng.rom.s;
        ng.fix_mask = ng.rom.s_size - 1;
    }
}

/* --- Interrupts ------------------------------------------------------------- */

static void update_irq(void)
{
    if (ng.rom.cd)
    {
        /* the CD: the raster timer (and the start's) at level 3, the CD's
         * at 2, vblank at 1 */
        m68k_set_irq((ng.irq3 || ng.irq2) ? 3 : ng.cd.irq ? 2 : ng.irq1 ? 1 : 0);
        return;
    }
    m68k_set_irq(ng.irq3 ? 3 : ng.irq2 ? 2 : ng.irq1 ? 1 : 0);
}

void ng_update_irq(void)
{
    update_irq();
}

int NG_HOT(ng_m68k_int_ack)(int level)
{
    if (!ng.rom.cd)
        return M68K_INT_ACK_AUTOVECTOR;
    /* the CD's own vectors, the interrupt cleared by its acknowledge
     * (Geolith): vblank 0x68, the CD's 0x54 / 0x58, the timer 0x64 */
    switch (level)
    {
    case 1:
        ng.irq1 = 0;
        update_irq();
        return 0x68 / 4;
    case 2:
        return ng_cd_irq_ack();
    case 3:
        ng.irq2 = ng.irq3 = 0;
        update_irq();
        return 0x64 / 4;
    default:
        return M68K_INT_ACK_AUTOVECTOR;
    }
}

/* the raster timer: (counter + 1) pixels, 2 68000 cycles each, from now */
static void irq2_arm(uint64_t now)
{
    ng.irq2_at = (int64_t)(now + 2u * ((uint64_t)ng.display_counter + 1u));
    if (ng.in_cpu)
        m68k_end_timeslice(); /* the run is planned again with it */
}

/* --- The Z80 and the sound latches ------------------------------------------ */

static inline uint64_t z_now(void)
{
    return ng.z_base - (int64_t)ng.z80.icount;
}

static void update_nmi(void)
{
    /* the CD: no NMI while the Z80 is not enabled (FF0183, Geolith) */
    z80_set_nmi_line(&ng.z80, ng.sound_pending && ng.nmi_enabled && (!ng.rom.cd || ng.cd.z80_enabled));
}

/* The Z80's map: 0x0000-0x7fff the start of M1, then four windows into it
 * (NEO-ZMC) of 16, 8, 4 and 2 KB, then its RAM at 0xf800. */
static const uint8_t zwin_first[4] = {0xf0, 0xe0, 0xc0, 0x80};
static const uint8_t zwin_pages[4] = {8, 16, 32, 64};

/* where in M1 page i (< 0xf8) of the Z80's map is */
static uint32_t zrom_ofs(int i)
{
    if (i < 0x80)
        return ((uint32_t)i << 8) % ng.rom.m1_size;
    const int w = i >= 0xf0 ? 0 : i >= 0xe0 ? 1 : i >= 0xc0 ? 2 : 3;
    const uint32_t mask = (ng.rom.m1_size - 1) & 0x3ffff;
    const uint32_t base = ((uint32_t)ng.zbank[w] << (11 + w)) & mask;
    return (base + ((uint32_t)(i - zwin_first[w]) << 8)) % ng.rom.m1_size;
}

/* page i of the Z80's map onto M1 at ofs: its hot copy when it has one (the
 * same bytes: M1 is a ROM, the Z80 never writes it) */
static void zmap_page(int i, uint32_t ofs)
{
    const uint8_t s = ng.zhot.slot_of ? ng.zhot.slot_of[ofs >> 8] & 0x7f : 0;
    ng.z80.rd_page[i] = s ? &ng.zhot.slots[(uint32_t)(s - 1) << 8] : &ng.rom.m1[ofs];
}

/* page i of the Z80's map, wherever it is now: 0x0000-0x7fff the MVS
 * BIOS's sm1 while the BIOS's side is in */
static void zmap(int i)
{
    if (i < 0x80 && bios_side() && ng.rom.sm1)
        ng.z80.rd_page[i] = &ng.rom.sm1[(uint32_t)i << 8];
    else
        zmap_page(i, zrom_ofs(i));
}

static void map_zbank(int w)
{
    for (int i = zwin_first[w]; i < zwin_first[w] + zwin_pages[w]; i++)
        zmap_page(i, zrom_ofs(i));
}

/* pico-neogeo: the Z80's program is in PSRAM, behind the 16 KB cache that
 * the 68000's program and the sprites' graphics share, and its opcode
 * fetches waited there more than it computed (Metal Slug: 4 ms a frame).
 * Its working set is small: 32 pages of 256 bytes hold 91% of Metal
 * Slug's fetches and all of Art of Fighting's. So the opcodes fetched per
 * page are counted, and every ZHOT_PERIOD frames the pages of M1 with the
 * most (the counts halved each time: the last frames weigh most) are
 * copied into the slots, those no longer among them given up. Only where
 * the bytes come from changes, so the machine runs the same. */
#define ZHOT_PERIOD 16

static void zhot_update(void)
{
    const int n = ng.zhot.nslots;
    /* the pages wanted: the most fetched first, a page of M1 once (two
     * pages of the map can show the same) */
    int nwant = 0;
    uint32_t taken[8] = {0};
    while (nwant < n)
    {
        int best = -1;
        uint32_t most = 0;
        for (int i = 0; i < 0xf8; i++)
            if (ng.zhot.count[i] > most && !(taken[i >> 5] & (1u << (i & 31))))
            {
                most = ng.zhot.count[i];
                best = i;
            }
        if (best < 0)
            break;
        taken[best >> 5] |= 1u << (best & 31);
        if (best < 0x80 && bios_side() && ng.rom.sm1)
            continue; /* the BIOS's sm1 there, not M1 */
        const uint32_t pg = zrom_ofs(best) >> 8;
        if (ng.zhot.slot_of[pg] & 0x80)
            continue;
        ng.zhot.slot_of[pg] |= 0x80;
        ng.zhot.want[nwant++] = pg;
    }
    for (int i = 0; i < 0xf8; i++)
        ng.zhot.count[i] >>= 1;
    /* the slots of pages no longer wanted freed, the others kept */
    for (int s = 0; s < n; s++)
    {
        const uint32_t pg = ng.zhot.page[s];
        if (pg == UINT32_MAX)
            continue;
        if (!(ng.zhot.slot_of[pg] & 0x80))
        {
            ng.zhot.slot_of[pg] = 0;
            ng.zhot.page[s] = UINT32_MAX;
        }
    }
    /* the wanted pages without a slot copied in */
    int s = 0;
    for (int k = 0; k < nwant; k++)
    {
        const uint32_t pg = ng.zhot.want[k];
        ng.zhot.slot_of[pg] &= 0x7f;
        if (ng.zhot.slot_of[pg])
            continue;
        while (ng.zhot.page[s] != UINT32_MAX)
            s++;
        memcpy(&ng.zhot.slots[(uint32_t)s << 8], &ng.rom.m1[pg << 8], 256);
        ng.zhot.page[s] = pg;
        ng.zhot.slot_of[pg] = (uint8_t)(s + 1);
    }
    for (int i = 0; i < 0xf8; i++)
        zmap(i);
}

uint32_t ng_z80_hot_bytes(int slots)
{
    if (ng.rom.cd)
        return 0; /* the CD's Z80 runs from RAM the 68000 writes */
    if (slots > 64)
        slots = 64;
    if (slots <= 0 || !ng.rom.m1_size)
        return 0;
    return 256u * (uint32_t)slots + 256u * 4u + (uint32_t)slots * 8u + (ng.rom.m1_size >> 8);
}

int ng_set_z80_hot(void *mem, int slots)
{
    if (ng.rom.cd)
        return 0;
    if (slots > 64)
        slots = 64;
    memset(&ng.zhot, 0, sizeof(ng.zhot));
    ng.z80.fetch_count = NULL;
    if (mem && slots > 0 && ng.rom.m1_size)
    {
        /* the slots first: aligned as the memory is */
        uint8_t *p = (uint8_t *)mem;
        ng.zhot.slots = p;
        p += 256u * (uint32_t)slots;
        ng.zhot.count = (uint32_t *)(void *)p;
        p += 256u * 4u;
        ng.zhot.page = (uint32_t *)(void *)p;
        p += (uint32_t)slots * 4u;
        ng.zhot.want = (uint32_t *)(void *)p;
        p += (uint32_t)slots * 4u;
        ng.zhot.slot_of = p;
        memset(ng.zhot.count, 0, 256u * 4u);
        memset(ng.zhot.slot_of, 0, ng.rom.m1_size >> 8);
        for (int s = 0; s < slots; s++)
            ng.zhot.page[s] = UINT32_MAX;
        ng.zhot.nslots = slots;
        ng.z80.fetch_count = ng.zhot.count;
    }
    for (int i = 0; i < 0xf8; i++)
        zmap(i);
    return ng.zhot.nslots;
}

static uint8_t z_read(z80_t *cpu, uint16_t a)
{
    (void)cpu;
    (void)a;
    return 0xff;
}

static void z_write(z80_t *cpu, uint16_t a, uint8_t d)
{
    (void)cpu;
    (void)a;
    (void)d; /* the ROM */
}

static uint8_t NG_HOT(z_in)(z80_t *cpu, uint16_t port)
{
    const unsigned p = port & 0xff;
    if (p == 0x00)
    {
        ng.sound_pending = 0;
        update_nmi();
        return ng.sound_latch;
    }
    if (p >= 0x04 && p <= 0x07)
    {
        int timed = 0;
        const uint8_t v = ng_ym_read(p & 3, z_now(), &timed);
        if (timed)
            z80_spin_break(cpu);
        return v;
    }
    if ((p & 0x0c) == 0x08)
    {
        if (!ng.rom.cd) /* the CD's Z80 sees its 64 KB of RAM, unbanked */
        {
            ng.zbank[p & 3] = port >> 8;
            map_zbank(p & 3);
        }
        z80_spin_break(cpu);
        return 0;
    }
    return 0;
}

static void NG_HOT(z_out)(z80_t *cpu, uint16_t port, uint8_t d)
{
    const unsigned p = port & 0xff;
    z80_spin_break(cpu);
    if (p == 0x00)
        ng.sound_latch = 0;
    else if (p >= 0x04 && p <= 0x07)
    {
        ng_ym_write(p & 3, d, z_now());
        z80_set_irq_line(&ng.z80, ng_ym_advance(z_now()));
    }
    else if (p == 0x08 || p == 0x18)
    {
        ng.nmi_enabled = p == 0x08;
        update_nmi();
    }
    else if (p == 0x0c)
        ng.sound_reply = d;
}

/* the CD's Z80 stopped: held in reset, or its bus the 68000's */
static inline int z80_stopped(void)
{
    return ng.rom.cd && (ng.cd.z80_busreq || ng.cd.z80_held);
}

/* the Z80 up to time t (Z80 cycles), stopping at the YM2610's timers */
static void NG_HOT(sound_sync)(uint64_t t)
{
    if (z_now() >= t)
        return;
    if (z80_stopped())
    {
        /* the time and the YM2610's timers go on */
        ng.z_base = t + (int64_t)ng.z80.icount;
        z80_set_irq_line(&ng.z80, ng_ym_advance(t));
        return;
    }
    NG_PROF_BEGIN();
    while (z_now() < t)
    {
        uint64_t next = ng_ym_next_event();
        if (next > t)
            next = t;
        if (next <= z_now())
        {
            z80_set_irq_line(&ng.z80, ng_ym_advance(z_now()));
            continue;
        }
        const int32_t n = (int32_t)(next - ng.z_base);
        ng.z_base = next;
        z80_run(&ng.z80, n);
        z80_set_irq_line(&ng.z80, ng_ym_advance(z_now()));
    }
    NG_PROF_END(NG_PROF_Z80);
}

void ng_sound_sync_now(void)
{
    sound_sync(ng_now() / 3);
}

/* FF0183: 0 holds the Z80 in reset (and resets the YM2610), anything else
 * resets it and lets it go (Geolith: on every such write) */
void ng_cd_z80_reset_line(int asserted)
{
    ng_sound_sync_now();
    if (asserted)
    {
        ng.cd.z80_enabled = 0;
        ng.cd.z80_held = 1;
        ng_ym_reset(z_now());
        z80_set_irq_line(&ng.z80, ng_ym_advance(z_now()));
    }
    else
    {
        ng.cd.z80_enabled = 1;
        ng.cd.z80_held = 0;
        z80_reset(&ng.z80);
    }
    update_nmi();
}

void ng_cd_z80_busreq(int held)
{
    ng_sound_sync_now();
    ng.cd.z80_busreq = (uint8_t)(held != 0);
}

static void sound_reset(void)
{
    const uint64_t t = ng.tcur == 0 ? 0 : z_now();
    ng.z_base = t;
    z80_init(&ng.z80);
    ng.z80.read = z_read;
    ng.z80.write = z_write;
    ng.z80.in = z_in;
    ng.z80.out = z_out;
    ng.z80.fetch_count = ng.zhot.count;
    if (ng.rom.cd)
    {
        /* 64 KB of RAM, all of its map */
        for (int i = 0; i < 0x100; i++)
            ng.z80.rd_page[i] = ng.z80.wr_page[i] = &ng.cd.mem.z80[(uint32_t)i << 8];
        z80_reset(&ng.z80);
        ng.sound_latch = ng.sound_pending = ng.sound_reply = 0;
        ng.nmi_enabled = 0;
        ng_ym_reset(t);
        return;
    }
    for (int i = 0; i < 0x80; i++)
        zmap(i);
    for (int i = 0xf8; i < 0x100; i++)
    {
        ng.z80.rd_page[i] = &ng.z80_ram[(i - 0xf8) << 8];
        ng.z80.wr_page[i] = &ng.z80_ram[(i - 0xf8) << 8];
    }
    /* MAME's initial banks (as if unbanked) */
    ng.zbank[0] = 0x1e;
    ng.zbank[1] = 0x0e;
    ng.zbank[2] = 0x06;
    ng.zbank[3] = 0x02;
    for (int w = 0; w < 4; w++)
        map_zbank(w);
    z80_reset(&ng.z80);
    ng.sound_latch = ng.sound_pending = ng.sound_reply = 0;
    ng.nmi_enabled = 0;
    ng_ym_reset(t);
}

/* --- The slow side of the 68000's bus --------------------------------------- */

/* The memory card, at 0x800000-0xbfffff: an 8-bit 2 KB card on D0-D7 of
 * the bus, a byte at each word address, enabled by /UDS (a word access, or
 * a byte write to an even address: the 68000 puts a byte on both halves of
 * the bus). The bank register (ng.card_bank) only matters for cards larger
 * than SNK's 2 KB ones. Read and written as MAME's ng_memcard does. */
static unsigned memcard_r(unsigned a)
{
    if (!ng.memcard || !(ng.latch & NG_LATCH_CARD_REGSEL))
        return 0xffff;
    return 0xff00u | ng.memcard[(a >> 1) & (NG_MEMCARD_BYTES - 1)];
}

static void memcard_w(unsigned a, unsigned v)
{
    if (!ng.memcard || (ng.latch & NG_LATCH_CARD_LOCK1) || !(ng.latch & NG_LATCH_CARD_UNLOCK2))
        return;
    uint8_t *b = &ng.memcard[(a >> 1) & (NG_MEMCARD_BYTES - 1)];
    if (*b != (uint8_t)v)
    {
        *b = (uint8_t)v;
        ng.memcard_written = 1;
    }
}

/* the CD's backup RAM: a byte at each word address (Geolith: any byte
 * write lands) */
static void bram_w(unsigned a, unsigned v)
{
    uint8_t *b = &ng.cd.mem.bram[(a >> 1) & (NG_CD_BRAM_BYTES - 1)];
    if (*b != (uint8_t)v)
    {
        *b = (uint8_t)v;
        ng.memcard_written = 1;
    }
}

void ng_set_memcard(uint8_t *card)
{
    ng.memcard = card;
    ng.memcard_written = 0;
}

int ng_memcard_written(void)
{
    const int w = ng.memcard_written;
    ng.memcard_written = 0;
    return w;
}

/* The card as UniBIOS 4.0 leaves a blank one it has formatted, worked out
 * from its writes on the host (hosttest/ng_host --memcard): first the
 * pattern of its test of the card (each pair of bytes the big-endian value
 * of twice its offset), which only bytes 0x04-0x05 and 0x18-0x1f keep from
 * before (zero here), then what formatting writes: the header with
 * "NEO-GEO" in every other byte, 0xff in every fourth byte of 0x40-0xbf, and
 * two 64-byte blocks from 0xc0 that start with five 0x02. The BIOS takes it
 * as formatted and leaves it alone at boot. */
void ng_memcard_format(uint8_t *card)
{
    static const uint8_t header[][2] = {
        {0x00, 0x56}, {0x01, 0x32}, {0x02, 0x02}, {0x03, 0x32}, {0x0a, 0x10}, {0x0d, 0x0a}, {0x0e, 0x0a},
        {0x20, 'N'},  {0x22, 'E'},  {0x24, 'O'},  {0x26, '-'},  {0x28, 'G'},  {0x2a, 'E'},  {0x2c, 'O'},
        {0x2e, 0x80}, {0x30, 0x02},
    };
    for (unsigned b = 0; b < NG_MEMCARD_BYTES; b += 2)
    {
        card[b] = (uint8_t)((2 * b) >> 8);
        card[b + 1] = (uint8_t)(2 * b);
    }
    memset(card, 0, 0x20);         /* the header: 0, but for */
    memset(&card[0x10], ' ', 8);   /* the user name: blank */
    for (unsigned i = 0; i < sizeof(header) / sizeof(header[0]); i++)
        card[header[i][0]] = header[i][1];
    for (unsigned b = 0x40; b < 0xc0; b += 4)
        card[b] = 0xff;
    for (unsigned b = 0xc0; b < 0x140; b += 0x40)
    {
        memset(&card[b], 0, 0x40);
        memset(&card[b], 0x02, 5);
    }
}

/* The MVS's backup RAM, written while the latch unlocks it (MAME's
 * save_ram_w) */
static void backup_w(unsigned a, uint16_t v, uint16_t mask)
{
    if (!(ng.latch & NG_LATCH_SRAM_UNLOCK))
        return;
    uint16_t *w = &ng.backup[(a >> 1) & (NG_BACKUP_WORDS - 1)];
    const uint16_t n = (uint16_t)((*w & ~mask) | (v & mask));
    if (n != *w)
    {
        *w = n;
        ng.backup_written |= (a & 0xff00) ? NG_BACKUP_ANY | NG_BACKUP_GAME : NG_BACKUP_ANY;
        ng.backup_sectors[(a >> 14) & 3] |= 1u << ((a >> 9) & 31);
    }
}

void ng_set_backup_ram(uint16_t *words)
{
    ng.backup = words;
    ng.backup_written = 0;
    memset(ng.backup_sectors, 0, sizeof(ng.backup_sectors));
}

int ng_backup_written(void)
{
    const int w = ng.backup_written;
    ng.backup_written = 0;
    return w;
}

void ng_backup_sectors(uint32_t sectors[NG_BACKUP_SECTORS / 32])
{
    for (unsigned i = 0; i < NG_BACKUP_SECTORS / 32; i++)
    {
        sectors[i] |= ng.backup_sectors[i];
        ng.backup_sectors[i] = 0;
    }
}

void ng_set_dips(unsigned on)
{
    ng.dips = (uint8_t)on;
}

/* what an unmapped read gives: the next word of the program (prefetch) */
static unsigned unmapped(void)
{
    return ng_m68k_fetch16(m68k_get_reg(NULL, M68K_REG_PC));
}

/* a pad, active low: up, down, left, right, A, B, C, D */
static unsigned pad(int player)
{
    return (~ng.inputs >> (8 * player)) & 0xff;
}

static unsigned in2(void)
{
    unsigned v = 0x00ff;
    v |= ((ng.inputs & NG_IN_START1) ? 0 : 0x100) | ((ng.inputs & NG_IN_START2) ? 0 : 0x400);
    if (ng.rom.mvs)
        v |= 0x8a00; /* no select buttons (an MV-1's are a multi-slot board's
                      * next and previous game); bit 15: an MVS */
    else
        v |= ((ng.inputs & NG_IN_SELECT1) ? 0 : 0x200) | ((ng.inputs & NG_IN_SELECT2) ? 0 : 0x800);
    if (!ng.memcard)
        v |= 0x7000; /* bits 12, 13: no card in the slot; 14: write protected */
    return v;        /* AES: bit 15 0 */
}

/* the MVS's REG_STATUS_A, its low byte: the coins and the service coin
 * (active low), 3-4 unused (high), 5 the slots' sense (an MV-1: low), the
 * calendar's TP and DATA OUT */
static unsigned status_a(void)
{
    unsigned v = 0x18 | ng_rtc_read();
    v |= (ng.inputs & NG_IN_COIN1) ? 0 : 0x01;
    v |= (ng.inputs & NG_IN_COIN2) ? 0 : 0x02;
    v |= (ng.inputs & NG_IN_SERVICE) ? 0 : 0x04;
    return v;
}

static unsigned lspc_mode(void)
{
    const uint64_t rel = ng_now() - ng.frame_t0;
    int v = ng_vpos_of((int)(rel / NG_LINE_CYCLES) % NG_LINES) + 0x100;
    if (v >= 0x200)
        v -= NG_LINES;
    return ((unsigned)v << 7) | (ng.anim_counter & 7);
}

unsigned NG_HOT(ng_m68k_read16_slow)(unsigned a)
{
    switch (a >> 16)
    {
    case 0x00:
        if (a < 0x80)
            return (ng.latch & NG_LATCH_CART_VECTORS) ? ng.rom.p[a >> 1] : ng.rom.bios[a >> 1];
        break;
    case 0x30:
    case 0x31:
        if (ng.rom.mvs) /* with A7: REG_SYSTYPE (the test button, an MV-1) */
            return (a & 0x80) ? (0xff00u | ((ng.inputs & NG_IN_TEST) ? 0 : 0x80)) : (pad(0) << 8) | (~ng.dips & 0xffu);
        return pad(0) << 8;
    case 0x32:
    case 0x33:
        sound_sync(ng_now() / 3);
        ng.stats.sound_reads++;
        ng_m68k_changes++;
        return ((unsigned)ng.sound_reply << 8) | (ng.rom.mvs ? status_a() : 0);
    case 0x34:
    case 0x35:
        return (pad(1) << 8) | (ng.rom.mvs ? 0xff : 0);
    case 0x38:
    case 0x39:
        return in2();
    case 0x3c:
    case 0x3d:
        switch ((a >> 1) & 3)
        {
        case 0:
        case 1:
            return ng_vram_read_buffer();
        case 2:
            return ng.vram_mod;
        default:
            ng_m68k_changes++;
            return lspc_mode();
        }
    default:
        if (ng.rom.cd)
        {
            /* the CD: the backup RAM in the odd bytes, the transfer area
             * and the CD's registers */
            if ((a >> 16) >= 0x80 && (a >> 16) < 0xc0)
                return 0xff00u | ng.cd.mem.bram[(a >> 1) & (NG_CD_BRAM_BYTES - 1)];
            if ((a >> 16) >= 0xd0)
                return ng_cd_read16(a);
            break;
        }
        if ((a >> 16) >= 0x80 && (a >> 16) < 0xc0)
            return memcard_r(a);
        if ((a >> 16) >= 0x20 && (a >> 16) < 0x30)
            return ng_prot_r16(a); /* a protection chip's pages */
        break;
    }
    return unmapped();
}

unsigned NG_HOT(ng_m68k_read8_slow)(unsigned a)
{
    if (ng.rom.cd && (a >> 16) >= 0x80 && !((a >> 16) >= 0xc0 && (a >> 16) < 0xd0))
    {
        if ((a >> 16) < 0xc0)
            return (a & 1) ? ng.cd.mem.bram[(a >> 1) & (NG_CD_BRAM_BYTES - 1)] : 0xff;
        return ng_cd_read8(a);
    }
    /* the memory card: its byte is on D0-D7 but the card is enabled by /UDS,
     * so a byte read gets nothing from it at either address (MAME) */
    if ((a >> 16) >= 0x80 && (a >> 16) < 0xc0)
        return 0xff;
    if ((a >> 16) == 0x3c || (a >> 16) == 0x3d)
    {
        if (a & 1)
            return unmapped() & 0xff; /* the LSB alone is not mapped */
    }
    const unsigned w = ng_m68k_read16_slow(a & ~1u);
    return (a & 1) ? (w & 0xff) : (w >> 8);
}

static void sound_command(uint8_t v)
{
    sound_sync(ng_now() / 3);
    ng.sound_latch = v;
    ng.sound_pending = 1;
    update_nmi();
    ng.stats.sound_cmds++;
}

/* the output port at 0x380001-0x3800ff (its offset, the odd bytes): the
 * memory card's bank; on the MVS the calendar too (the controllers' select,
 * the coin counters and lockouts and the LEDs are not kept) */
static void io_control_w(unsigned offset, unsigned v)
{
    if (!ng.rom.mvs)
    {
        if ((offset & 0x38) == 0x08)
            ng.card_bank = v & 7;
        return;
    }
    switch (offset & 0x78)
    {
    case 0x08:
        ng.card_bank = v & 7;
        break;
    case 0x28:
        ng_rtc_write(v);
        break;
    default:
        break;
    }
}

static void NG_HOT(bank_select)(unsigned v)
{
    if (ng.rom.p_size <= 0x100000u)
        return;
    unsigned bank = v & 7;
    if ((bank + 1) * 0x100000u >= ng.rom.p_size)
        bank = 0;
    if (ng.bank_base != (bank + 1) * 0x100000u)
    {
        ng.bank_base = (bank + 1) * 0x100000u;
        map_bank();
    }
}

static void NG_HOT(latch_w)(unsigned n)
{
    const uint8_t bit = (uint8_t)(1u << (n & 7));
    const uint8_t old = ng.latch;
    if (n & 8)
        ng.latch |= bit;
    else
        ng.latch &= (uint8_t)~bit;
    if (old == ng.latch)
        return;
    if (bit == NG_LATCH_CART_VECTORS)
        map_vectors();
    else if (bit == NG_LATCH_CART_FIX)
    {
        if (!ng.rom.mvs)
            return;
        ng_video_sync();
        sound_sync(ng_now() / 3); /* the Z80 up to now on the program it had */
        map_fix();
        for (int i = 0; i < 0x80; i++)
            zmap(i);
    }
    else if (bit == NG_LATCH_PALBANK || bit == NG_LATCH_SHADOW)
    {
        if (bit == NG_LATCH_PALBANK)
            ng.stats.palbank_changes++;
        else
            ng.stats.shadow_changes++;
        ng_video_sync();
        map_palette();
        ng_palette_refresh();
    }
}

static void NG_HOT(video_w)(unsigned reg, unsigned v)
{
    switch (reg)
    {
    case 0:
        ng.stats.vram_addr_writes++;
        ng_vram_addr_w((uint16_t)v); /* waits itself where it must */
        break;
    case 1:
        ng_vram_data_w((uint16_t)v); /* waits itself where it must */
        break;
    case 2:
        ng_vram_mod_w((uint16_t)v);
        break;
    case 3:
        ng_video_sync();
        ng.anim_speed = (uint8_t)(v >> 8);
        ng.anim_disabled = (v >> 3) & 1;
        ng.irq2ctrl = v & 0xf0;
        break;
    case 4:
        ng.display_counter = (ng.display_counter & 0xffff) | ((uint32_t)v << 16);
        break;
    case 5:
        ng.display_counter = (ng.display_counter & 0xffff0000u) | v;
        if (ng.irq2ctrl & 0x20)
            irq2_arm(ng_now());
        break;
    case 6:
        if (v & 1)
            ng.irq3 = 0;
        if (v & 2)
            ng.irq2 = 0;
        if (v & 4)
            ng.irq1 = 0;
        update_irq();
        break;
    default:
        break;
    }
}

void NG_HOT(ng_m68k_write16_slow)(unsigned a, unsigned v)
{
    ng_m68k_changes++;
    /* REG_VRAMRW first: the games write their sprite tables through it,
     * 2000 words a frame in Metal Slug 2's play */
    if ((a & 0xfe000e) == 0x3c0002)
    {
        ng_vram_data_w((uint16_t)v);
        return;
    }
    const unsigned pg = a >> 16;
    if (pg >= 0x40 && pg < 0x80)
    {
        ng_palette_w(((ng.latch & NG_LATCH_PALBANK) ? 0x1000 : 0) + ((a >> 1) & 0xfff), (uint16_t)v, 0xffff);
        return;
    }
    if (pg >= 0x20 && pg < 0x30 && ng.rom.prot && ng_prot_w16(a, v, 0xffff))
        return;
    if (ng.rom.cd && pg >= 0x80 && !(pg >= 0xc0 && pg < 0xd0))
    {
        if (pg < 0xc0)
            bram_w(a, v & 0xff);
        else
            ng_cd_write16(a, v);
        return;
    }
    switch (pg)
    {
    case 0x2f:
        if (a >= 0x2ffff0 && !ng.rom.cd)
            bank_select(v);
        break;
    case 0x30:
    case 0x31:
        if (ng.rom.mvs || ng.rom.cd)
            ng.wd_kick = ng_now(); /* the watchdog, at 0x300001 */
        break;
    case 0x32:
    case 0x33:
        sound_command((uint8_t)(v >> 8));
        break;
    case 0x38:
    case 0x39:
        io_control_w((a >> 1) & 0x7f, v & 0xff);
        break;
    case 0x3a:
    case 0x3b:
        latch_w((a >> 1) & 0xf);
        break;
    case 0x3c:
    case 0x3d:
        video_w((a >> 1) & 7, v);
        break;
    default:
        if (pg >= 0x80 && pg < 0xc0)
            memcard_w(a, v);
        else if (pg >= 0xd0 && pg < 0xe0 && ng.rom.mvs)
            backup_w(a, (uint16_t)v, 0xffff);
        break;
    }
}

void NG_HOT(ng_m68k_write8_slow)(unsigned a, unsigned v)
{
    ng_m68k_changes++;
    const unsigned pg = a >> 16;
    if (pg >= 0x40 && pg < 0x80)
    {
        const unsigned o = ((ng.latch & NG_LATCH_PALBANK) ? 0x1000 : 0) + ((a >> 1) & 0xfff);
        if (a & 1)
            ng_palette_w(o, (uint16_t)v, 0x00ff);
        else
            ng_palette_w(o, (uint16_t)(v << 8), 0xff00);
        return;
    }
    if (pg >= 0x20 && pg < 0x30 && ng.rom.prot &&
        ng_prot_w16(a & ~1u, (a & 1) ? v : v << 8, (a & 1) ? 0x00ffu : 0xff00u))
        return;
    if (ng.rom.cd && pg >= 0x80 && !(pg >= 0xc0 && pg < 0xd0))
    {
        if (pg < 0xc0)
            bram_w(a, v);
        else
            ng_cd_write8(a, v);
        return;
    }
    switch (pg)
    {
    case 0x2f:
        if (a >= 0x2ffff0 && !ng.rom.cd)
            bank_select((a & 1) ? v : v << 8);
        break;
    case 0x30:
    case 0x31:
        if ((a & 1) && (ng.rom.mvs || ng.rom.cd))
            ng.wd_kick = ng_now(); /* the watchdog */
        break;
    case 0x32:
    case 0x33:
        if (!(a & 1))
            sound_command((uint8_t)v);
        break;
    case 0x38:
    case 0x39:
        if (a & 1)
            io_control_w((a >> 1) & 0x7f, v);
        break;
    case 0x3a:
    case 0x3b:
        if (a & 1)
            latch_w((a >> 1) & 0xf);
        break;
    case 0x3c:
    case 0x3d:
        if (!(a & 1))
            video_w((a >> 1) & 7, (v << 8) | v); /* the MSB alone: both bytes */
        break;
    default:
        if (pg >= 0x80 && pg < 0xc0 && !(a & 1))
            memcard_w(a, v);
        else if (pg >= 0xd0 && pg < 0xe0 && ng.rom.mvs)
            backup_w(a, (uint16_t)((a & 1) ? v : v << 8), (a & 1) ? 0x00ff : 0xff00);
        break;
    }
}

/* --- The frame --------------------------------------------------------------- */

/* the 68000 from tcur to `end` (it may run over by an instruction) */
static void NG_HOT(run_to)(uint64_t end)
{
    if (ng.tcur >= end)
        return;
    ng.slice_t0 = ng.tcur;
    ng.in_cpu = 1;
    const int done = m68k_execute((int)(end - ng.tcur));
    ng.in_cpu = 0;
    ng.tcur = ng.slice_t0 + (uint64_t)done;
}

static void irq2_expire(void)
{
    const uint64_t at = (uint64_t)ng.irq2_at;
    ng.irq2_at = -1;
    if (ng.irq2ctrl & 0x10)
    {
        ng.irq2 = 1;
        ng.stats.irq2++;
        update_irq();
    }
    if (ng.irq2ctrl & 0x80)
    {
        ng.irq2_at = (int64_t)(at + 2u * ((uint64_t)ng.display_counter + 1u));
    }
}

void NG_HOT(ng_run_frame)(uint32_t inputs)
{
    ng.inputs = inputs;
    const uint64_t t0 = ng.frame_t0;
    const uint64_t end = t0 + NG_FRAME_CYCLES;
    /* the fixed events still to come this frame */
    static const uint32_t fixed[3] = {NG_T_VBLANK_IRQ, NG_T_VBLANK_RELOAD, NG_T_ANIM};
    int next_fixed = 0;
    /* in step with a display: slices of a line while rows are to be drawn
     * (from the line start that draws row 0) */
    const int paced = ng.row_hook && ng.draw_on;
    enum
    {
        ROW_K0 = NG_LINES - NG_FRAME_LINE0 + NG_PIC_TOP + 1
    };
    const uint32_t spins0 = ng.z80.spins;
    extern uint32_t ng_m68k_spins;
    extern int ng_m68k_keep_spin;
    const uint32_t mspins0 = ng_m68k_spins;
    /* the last run stopped only to draw (at a line start, no event): the
     * 68000's polling loop detector goes on from where it was */
    int only_drawn = 0;
    for (;;)
    {
        /* the events due */
        for (;;)
        {
            const uint64_t tf = next_fixed < 3 ? t0 + fixed[next_fixed] : UINT64_MAX;
            const uint64_t ti = ng.irq2_at >= 0 ? (uint64_t)ng.irq2_at : UINT64_MAX;
            const uint64_t tc = ng.rom.cd ? ng.cd.next : UINT64_MAX; /* the CD's sector timer */
            if (tf <= ng.tcur || ti <= ng.tcur || tc <= ng.tcur)
                only_drawn = 0;
            if (tf <= ng.tcur && tf <= ti && tf <= tc)
            {
                switch (next_fixed++)
                {
                case 0:
                    if (ng.rom.cd && ng_cd_vbl_masked())
                        ng.cd.vbl_pending = 1; /* until FF0004 lets it through */
                    else
                    {
                        ng.irq1 = 1;
                        update_irq();
                    }
                    break;
                case 1:
                    if (ng.irq2ctrl & 0x40)
                        irq2_arm(tf);
                    break;
                default:
                    ng_video_sync();
                    ng_anim_tick();
                    break;
                }
            }
            else if (ti <= ng.tcur && ti <= tc)
                irq2_expire();
            else if (tc <= ng.tcur)
                ng_cd_tick();
            else
                break;
        }
        if (ng.tcur >= end)
            break;
        uint64_t until = end;
        if (next_fixed < 3 && t0 + fixed[next_fixed] < until)
            until = t0 + fixed[next_fixed];
        if (ng.irq2_at >= 0 && (uint64_t)ng.irq2_at < until)
            until = (uint64_t)ng.irq2_at;
        if (ng.rom.cd && ng.cd.next < until)
            until = ng.cd.next;
        int to_draw = 0;
        if (paced && ng.draw_on) /* (the pager's hold may stop the drawing) */
        {
            /* the rows due drawn (or handed over), and the run to the next
             * row's line start */
            ng_video_advance();
            const int nk = ng_video_next_k();
            if (nk < NG_LINES)
            {
                const uint64_t tl = t0 + (uint64_t)(nk < ROW_K0 ? ROW_K0 : nk) * NG_LINE_CYCLES;
                if (tl < until)
                {
                    until = tl;
                    to_draw = 1;
                }
            }
        }
        ng_m68k_keep_spin = only_drawn;
        run_to(until);
        only_drawn = to_draw && ng.tcur >= until;
    }
    ng_m68k_keep_spin = 0;
    ng_video_frame_end();
    sound_sync(end / 3);
    ng_ym_frame_end(end / 3);
    if (ng.rom.cd)
    {
        ng_cd_frame_end(end);
        /* the sprites' graphics written: the cache's lines written back, as
         * the drawing's fetch reads PSRAM past the cache (ng_fetch.c) - seen
         * from the next frame on */
        if (ng.cd.spr_written)
        {
            ng.cd.spr_written = 0;
            ng_fetch_reset();
        }
    }
    ng.frame_t0 = end;
    ng.stats.frames++;
    /* the MVS's watchdog: 3244030 ticks of the 24 MHz clock without a kick
     * reset the machine (MAME), here at the frame's end */
    if ((ng.rom.mvs || (ng.rom.cd && ng.cd.wd_on)) && ng.tcur - ng.wd_kick > 3244030u / 2u)
    {
        ng.stats.watchdog_resets++;
        ng_reset();
    }
    if (ng.zhot.nslots && ++ng.zhot.frames >= ZHOT_PERIOD)
    {
        ng.zhot.frames = 0;
        zhot_update();
    }
    ng.stats.z80_spins += ng.z80.spins - spins0;
    ng.stats.m68k_spins += ng_m68k_spins - mspins0;
}

/* --- Start ------------------------------------------------------------------ */

void ng_init(void)
{
    memset(&ng, 0, sizeof(ng));
    ng.irq2_at = -1;
    ng_video_init();
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    ng_rtc_set_time(2000, 1, 1, 6, 0, 0, 0);
}

void ng_set_framebuffer(uint16_t *fb, int stride)
{
    ng.fb = fb;
    ng.fb_stride = stride;
}

static void machine_reset(void)
{
    ng.latch = 0;
    map_fix();
    ng.wd_kick = ng.tcur;
    ng.bank_base = ng.rom.p_size > 0x100000u && !ng.rom.cd ? 0x100000u : 0;
    ng.card_bank = 0;
    ng_prot_reset();
    ng.irq1 = ng.irq2 = 0;
    ng.irq2ctrl = 0;
    ng.display_counter = 0;
    ng.irq2_at = -1;
    map_pages();
    ng_video_reset();
    sound_reset();
    if (ng.rom.cd)
        ng_cd_reset();
    update_irq();
    /* the vectors are the BIOS's: the stack and the start from there */
    m68k_pulse_reset();
    m68k_set_reg(M68K_REG_SP, ((uint32_t)ng.rom.bios[0] << 16) | ng.rom.bios[1]);
    m68k_set_reg(M68K_REG_PC, ((uint32_t)ng.rom.bios[2] << 16) | ng.rom.bios[3]);
}

static void power_on(const ng_rom_t *rom);

int ng_start(const ng_rom_t *rom)
{
    if (!rom->bios || !rom->p || rom->p_size < 0x10000 || (rom->p_size & 0xffff) || !rom->m1 ||
        rom->m1_size < 0x10000 || (rom->m1_size & (rom->m1_size - 1)) || !rom->s || !rom->s_size || !rom->c ||
        rom->c_size < 0x80 || !rom->va || !ng.vram_cold || !ng.pal || (rom->mvs && !ng.backup) ||
        (rom->prot == NG_PROT_PVC && !rom->cart_ram) || rom->cd)
        return 0;
    power_on(rom);
    return 1;
}

/* the CD's RAM as at power on (the backup RAM kept) */
static void cd_clear(void)
{
    memset(ng.cd.mem.prg, 0, NG_CD_PRG_BYTES);
    memset(ng.cd.mem.spr, 0, NG_CD_SPR_BYTES);
    memset(ng.cd.mem.pcm, 0, NG_CD_PCM_BYTES);
    memset(ng.cd.mem.z80, 0, NG_CD_Z80_BYTES);
    memset(ng.cd.mem.fix, 0, NG_CD_FIX_BYTES);
    memset(ng.cd.mem.sectors, 0, NG_CD_SECTOR_BUF_BYTES);
    ng.cd.spr_written = 1; /* (the cache written back at the first frame's end) */
    ng_cd_power_on();
}

int ng_start_cd(const ng_cd_t *cd)
{
    const int kind = ng_cd_bios_kind(cd->bios);
    if (kind == NG_CD_BIOS_UNKNOWN || !cd->prg || !cd->spr || !cd->pcm || !cd->z80 || !cd->fix || !cd->bram ||
        !cd->sectors || !cd->audio || !ng.vram_cold || !ng.pal)
        return 0;
    ng_rom_t rom;
    memset(&rom, 0, sizeof(rom));
    rom.bios = cd->bios;
    rom.p = cd->prg;
    rom.p_size = NG_CD_PRG_BYTES;
    rom.c = cd->spr;
    rom.c_size = NG_CD_SPR_BYTES;
    rom.s = cd->fix;
    rom.s_size = NG_CD_FIX_BYTES;
    rom.m1 = cd->z80;
    rom.m1_size = NG_CD_Z80_BYTES;
    rom.va = cd->pcm;
    rom.va_size = NG_CD_PCM_BYTES;
    rom.cd = 1;
    ng.cd.mem = *cd;
    ng.cd.kind = kind;
    ng.memcard = cd->bram; /* the slot's card, in REG_STATUS_B: always in */
    ng.memcard_written = 0;
    cd_clear();
    power_on(&rom);
    return 1;
}

static void power_on(const ng_rom_t *rom)
{
    ng.rom = *rom;
    memset(&ng.zhot, 0, sizeof(ng.zhot)); /* a new game: ng_set_z80_hot() again */
    if (!ng.rom.c_hi || ng.rom.c_split > ng.rom.c_size)
        ng.rom.c_split = ng.rom.c_size;
    if (!ng.rom.vb)
    {
        ng.rom.vb = ng.rom.va;
        ng.rom.vb_size = ng.rom.va_size;
    }
    /* the sprites' graphics: MAME masks the tile address to a power of two */
    uint32_t pixels = 1;
    while (pixels < rom->c_size * 2u)
        pixels <<= 1;
    ng.c_mask = pixels - 1;
    ng.frame_t0 = 0;
    ng.tcur = 0;
    memset(ng.ram, 0, sizeof(ng.ram));
    ng_vram_clear();
    memset(ng.pal, 0, NG_PALETTE_WORDS * sizeof(uint16_t));
    ng.irq3 = 1; /* at power on, not at a reset */
    ng_rtc_power_on();
    ng_prot_power_on();
    machine_reset();
}

void ng_reset(void)
{
    const uint64_t t = ng.tcur;
    machine_reset();
    ng.tcur = t;
}

void ng_power_cycle(void)
{
    const uint64_t t = ng.tcur;
    memset(ng.ram, 0, sizeof(ng.ram));
    ng_vram_clear();
    memset(ng.pal, 0, NG_PALETTE_WORDS * sizeof(uint16_t));
    ng.irq3 = 1;
    ng_prot_power_on();
    if (ng.rom.cd)
        cd_clear();
    machine_reset();
    ng.tcur = t;
}

uint32_t ng_state_crc(void)
{
    mz_ulong c = mz_crc32(MZ_CRC32_INIT, (const unsigned char *)ng.ram, sizeof(ng.ram));
    for (unsigned a = 0, n; a < 0x8800; a += n)
    {
        const uint16_t *w = ng_vram_run(a, &n);
        if (a + n > 0x8600 && a < 0x8700) /* the line lists: 0x8600-0x86ff */
        {
            const unsigned keep = a < 0x8600 ? 0x8600 - a : 0;
            c = mz_crc32(c, (const unsigned char *)w, keep * 2);
            if (a + n > 0x8700)
                c = mz_crc32(c, (const unsigned char *)(w + (0x8700 - a)), (a + n - 0x8700) * 2);
            continue;
        }
        c = mz_crc32(c, (const unsigned char *)w, n * 2);
    }
    c = mz_crc32(c, (const unsigned char *)ng.pal, NG_PALETTE_WORDS * sizeof(uint16_t));
    c = mz_crc32(c, ng.z80_ram, sizeof(ng.z80_ram));
    return (uint32_t)c;
}

void *ng_scratch(uint32_t *size)
{
    *size = sizeof(ng.ram);
    return ng.ram;
}

const uint16_t *ng_debug_pens(void)
{
    return ng.pens;
}

unsigned ng_debug_latch(void)
{
    return ng.latch;
}

const ng_stats_t *ng_stats(void)
{
    return &ng.stats;
}

uint32_t ng_m68k_pc(void)
{
    return m68k_get_reg(NULL, M68K_REG_PC);
}

uint32_t ng_z80_pc(void)
{
    return ng.z80.pc.w;
}
