/*
 * The cartridges' protection chips that work while the game runs (ng.h,
 * ng_rom_t.prot). Darksoft's data is decrypted already (and kof98's and
 * mslugx's checks patched out), so what is left are the chips the program
 * talks to on its bus, in its bank window at 0x200000-0x2fffff:
 *
 *   - PRO-CT0 (Fatal Fury 2, Super Sidekicks): a shift register the program
 *     loads and shifts by writing to the window, and reads back from it
 *     (MAME's alpha_8921 and fatfury2_prot, both BSD-3-Clause).
 *   - SMA (King of Fighters '99 and 2000, Garou, Metal Slug 3): its own
 *     bank switch, whose number selects one of the chip's bank offsets, a
 *     random number generator, and a constant (MAME's sma_prot, BSD-3-Clause).
 *   - PVC (Metal Slug 5, SNK vs. Capcom, King of Fighters 2003): 8 KB of RAM
 *     at 0x2fe000, with a colour packer and unpacker, and the bank switch
 *     through it (MAME's pvc_prot, BSD-3-Clause).
 *
 * Only the slow side of the bus comes here (ng.c): the window's pages the
 * chips need are taken out of the 68000's fast pages (ng_prot_pages()).
 */
#include "ng_internal.h"

#include <string.h>

/* bit n of v */
#define BIT(v, n) (((v) >> (n)) & 1u)

int ng_protection(const char *machine)
{
    static const struct
    {
        const char *machine;
        int prot;
    } kinds[] = {
        {"fatfur2", NG_PROT_CT0},         {"kof99", NG_PROT_SMA_KOF99},   {"garou", NG_PROT_SMA_GAROU},
        {"garouh", NG_PROT_SMA_GAROUH},   {"mslug3", NG_PROT_SMA_MSLUG3}, {"mslug3a", NG_PROT_SMA_MSLUG3A},
        {"kof2000", NG_PROT_SMA_KOF2000}, {"mslug5", NG_PROT_PVC},        {"svc", NG_PROT_PVC},
        {"kof2003", NG_PROT_PVC},         {"kof2003h", NG_PROT_PVC},
    };
    for (unsigned i = 0; machine && i < sizeof(kinds) / sizeof(kinds[0]); i++)
        if (!strcmp(machine, kinds[i].machine))
            return kinds[i].prot;
    return NG_PROT_NONE;
}

int ng_fix_banking(const char *machine)
{
    /* MAME's cartridges' get_fixed_bank_type(), by the machines that use them */
    static const char *const garou[] = {"bangbead", "ganryu",  "garou",   "garouh",   "jockeygp", "kof2001",
                                        "kof99",    "kof99k",  "ms5plus", "mslug3",   "mslug3a",  "mslug3h",
                                        "mslug4",   "mslug5",  "nitd",    "pnyaa",    "preisle2", "rotd",
                                        "s1945p",   "samsh5sp", "samsho5", "sengoku3", "zupapa"};
    static const char *const kof2000[] = {"kof2000", "kof2000n", "kof2003", "kof2003h", "matrim", "svc"};
    for (unsigned i = 0; machine && i < sizeof(garou) / sizeof(garou[0]); i++)
        if (!strcmp(machine, garou[i]))
            return NG_FIX_BANK_GAROU;
    for (unsigned i = 0; machine && i < sizeof(kof2000) / sizeof(kof2000[0]); i++)
        if (!strcmp(machine, kof2000[i]))
            return NG_FIX_BANK_KOF2000;
    return NG_FIX_BANK_NONE;
}

static int is_sma(void)
{
    return ng.rom.prot >= NG_PROT_SMA_KOF99 && ng.rom.prot <= NG_PROT_SMA_KOF2000;
}

void ng_prot_power_on(void)
{
    ng.ct0_sr = 0;
    if (ng.rom.prot == NG_PROT_PVC)
        memset(ng.rom.cart_ram, 0, NG_CART_RAM_WORDS * sizeof(uint16_t));
}

void ng_prot_reset(void)
{
    ng.sma_rng = 0x2345;
}

/* The window's pages the chip needs on the slow side, after each bank
 * switch: PRO-CT0 all of them; SMA from its constant at 0x2fe446 on, PVC
 * from its RAM at 0x2fe000 on (the rest of 0x2f0000 stays the program's). */
void ng_prot_pages(void)
{
    if (ng.rom.prot == NG_PROT_CT0)
        for (int pg = 0x20; pg < 0x30; pg++)
            ng_rd[pg].ptr = NULL;
    else if (is_sma())
        ng_rd[0x2f].span = 0xe446;
    else if (ng.rom.prot == NG_PROT_PVC)
        ng_rd[0x2f].span = 0xe000;
}

/* the program's word in the bank window at a */
static unsigned bank_word(unsigned a)
{
    return ng.rom.p[((ng.bank_base + (a & 0xffffeu)) % ng.rom.p_size) >> 1];
}

/* --- PRO-CT0 ---------------------------------------------------------------- */

/* the outputs GAD and GBD (4 bits each) for the pins H and EVEN */
static unsigned ct0_read(unsigned offset)
{
    const uint32_t sr = ng.ct0_sr;
    unsigned gad, gbd;
    if (BIT(offset, 2)) /* H */
    {
        gbd = (BIT(sr, 30) << 3) | (BIT(sr, 22) << 2) | (BIT(sr, 14) << 1) | BIT(sr, 6);
        gad = (BIT(sr, 31) << 3) | (BIT(sr, 23) << 2) | (BIT(sr, 15) << 1) | BIT(sr, 7);
    }
    else
    {
        gbd = (BIT(sr, 25) << 3) | (BIT(sr, 17) << 2) | (BIT(sr, 9) << 1) | BIT(sr, 1);
        gad = (BIT(sr, 24) << 3) | (BIT(sr, 16) << 2) | (BIT(sr, 8) << 1) | BIT(sr, 0);
    }
    if (BIT(offset, 1)) /* EVEN */
    {
        const unsigned t = gad;
        gad = gbd;
        gbd = t;
    }
    /* D0-D7: GAD2 GAD3 GAD0 GAD1 GBD2 GBD3 GBD0 GBD1 */
    return ((gbd & 3) << 6) | (((gbd >> 2) & 3) << 4) | ((gad & 3) << 2) | ((gad >> 2) & 3);
}

/* C0-C15 from D0-D15, C16-C31 from A4-A19: bits 0-7 to the even, 8-15 to
 * the odd positions of each byte pair (bitswap 15,11,14,10,13,9,12,8,7,3,6,
 * 2,5,1,4,0) */
static uint32_t ct0_c(unsigned v)
{
    uint32_t c = 0;
    for (int i = 0; i < 4; i++)
    {
        c |= (uint32_t)BIT(v, i) << (2 * i);
        c |= (uint32_t)BIT(v, i + 4) << (2 * i + 1);
        c |= (uint32_t)BIT(v, i + 8) << (2 * i + 8);
        c |= (uint32_t)BIT(v, i + 12) << (2 * i + 9);
    }
    return c;
}

/* a write: the clock's falling edge - LOAD (A1) loads C, else H (A3) shifts
 * each byte's six bits left by two, or else right */
static void ct0_write(unsigned offset, unsigned v)
{
    const uint32_t sr = ng.ct0_sr;
    if (BIT(offset, 0))
        ng.ct0_sr = (ct0_c((offset >> 3) & 0xffff) << 16) | ct0_c(v);
    else if (BIT(offset, 2))
        ng.ct0_sr = (((sr >> 24) & 0x3f) << 26) | (((sr >> 16) & 0x3f) << 18) | (((sr >> 8) & 0x3f) << 10) |
                    ((sr & 0x3f) << 2);
    else
        ng.ct0_sr = (((sr >> 26) & 0x3f) << 24) | (((sr >> 18) & 0x3f) << 16) | (((sr >> 10) & 0x3f) << 8) |
                    ((sr >> 2) & 0x3f);
}

/* --- SMA --------------------------------------------------------------------- */

typedef struct
{
    uint32_t bank_w;           /* the bank switch's address */
    uint32_t rng_a, rng_b;     /* the random numbers' (0: none) */
    uint8_t bits[6];           /* the bank number's bits in the written word */
    uint8_t count;             /* bank offsets defined (the rest: 0) */
    uint32_t ofs[52];
} sma_t;

static const sma_t sma_kinds[] = {
    /* kof99 */
    {0x2ffff0, 0x2ffff8, 0x2ffffa, {5, 12, 10, 8, 6, 14}, 33,
     {0x000000, 0x100000, 0x200000, 0x300000, 0x3cc000, 0x4cc000, 0x3f2000, 0x4f2000, 0x407800,
      0x507800, 0x40d000, 0x50d000, 0x417800, 0x517800, 0x420800, 0x520800, 0x424800, 0x524800,
      0x429000, 0x529000, 0x42e800, 0x52e800, 0x431800, 0x531800, 0x54d000, 0x551000, 0x567000,
      0x592800, 0x588800, 0x581800, 0x599800, 0x594800, 0x598000}},
    /* garou */
    {0x2fffc0, 0x2fffcc, 0x2ffff0, {12, 14, 6, 7, 9, 5}, 51,
     {0x000000, 0x100000, 0x200000, 0x300000, 0x280000, 0x380000, 0x2d0000, 0x3d0000, 0x2f0000,
      0x3f0000, 0x400000, 0x500000, 0x420000, 0x520000, 0x440000, 0x540000, 0x498000, 0x598000,
      0x4a0000, 0x5a0000, 0x4a8000, 0x5a8000, 0x4b0000, 0x5b0000, 0x4b8000, 0x5b8000, 0x4c0000,
      0x5c0000, 0x4c8000, 0x5c8000, 0x4d0000, 0x5d0000, 0x458000, 0x558000, 0x460000, 0x560000,
      0x468000, 0x568000, 0x470000, 0x570000, 0x478000, 0x578000, 0x480000, 0x580000, 0x488000,
      0x588000, 0x490000, 0x590000, 0x5d0000, 0x5d8000, 0x5e0000, 0x5e8000}},
    /* garouh */
    {0x2fffc0, 0x2fffcc, 0x2ffff0, {13, 11, 2, 14, 8, 4}, 52,
     {0x000000, 0x100000, 0x200000, 0x300000, 0x280000, 0x380000, 0x2d0000, 0x3d0000, 0x2c8000,
      0x3c8000, 0x400000, 0x500000, 0x420000, 0x520000, 0x440000, 0x540000, 0x598000, 0x698000,
      0x5a0000, 0x6a0000, 0x5a8000, 0x6a8000, 0x5b0000, 0x6b0000, 0x5b8000, 0x6b8000, 0x5c0000,
      0x6c0000, 0x5c8000, 0x6c8000, 0x5d0000, 0x6d0000, 0x458000, 0x558000, 0x460000, 0x560000,
      0x468000, 0x568000, 0x470000, 0x570000, 0x478000, 0x578000, 0x480000, 0x580000, 0x488000,
      0x588000, 0x490000, 0x590000, 0x5d8000, 0x6d8000, 0x5e0000, 0x6e0000}},
    /* mslug3 */
    {0x2fffe4, 0, 0, {9, 3, 6, 15, 12, 14}, 49,
     {0x000000, 0x020000, 0x040000, 0x060000, 0x070000, 0x090000, 0x0b0000, 0x0d0000, 0x0e0000,
      0x0f0000, 0x120000, 0x130000, 0x140000, 0x150000, 0x180000, 0x190000, 0x1a0000, 0x1b0000,
      0x1e0000, 0x1f0000, 0x200000, 0x210000, 0x240000, 0x250000, 0x260000, 0x270000, 0x2a0000,
      0x2b0000, 0x2c0000, 0x2d0000, 0x300000, 0x310000, 0x320000, 0x330000, 0x360000, 0x370000,
      0x380000, 0x390000, 0x3c0000, 0x3d0000, 0x400000, 0x410000, 0x440000, 0x450000, 0x460000,
      0x470000, 0x4a0000, 0x4b0000, 0x4c0000}},
    /* mslug3a */
    {0x2fffe4, 0, 0, {11, 12, 6, 1, 3, 15}, 49,
     {0x000000, 0x030000, 0x040000, 0x070000, 0x080000, 0x0a0000, 0x0c0000, 0x0e0000, 0x0f0000,
      0x100000, 0x130000, 0x140000, 0x150000, 0x160000, 0x190000, 0x1a0000, 0x1b0000, 0x1c0000,
      0x1f0000, 0x200000, 0x210000, 0x220000, 0x250000, 0x260000, 0x270000, 0x280000, 0x2b0000,
      0x2c0000, 0x2d0000, 0x2e0000, 0x310000, 0x320000, 0x330000, 0x340000, 0x370000, 0x380000,
      0x390000, 0x3a0000, 0x3d0000, 0x3e0000, 0x400000, 0x410000, 0x440000, 0x450000, 0x460000,
      0x470000, 0x4a0000, 0x4b0000, 0x4c0000}},
    /* kof2000 */
    {0x2fffec, 0x2fffd8, 0x2fffda, {5, 10, 3, 7, 14, 15}, 36,
     {0x000000, 0x100000, 0x200000, 0x300000, 0x3f7800, 0x4f7800, 0x3ff800, 0x4ff800, 0x407800,
      0x507800, 0x40f800, 0x50f800, 0x416800, 0x516800, 0x41d800, 0x51d800, 0x424000, 0x524000,
      0x523800, 0x623800, 0x526000, 0x626000, 0x528000, 0x628000, 0x52a000, 0x62a000, 0x52b800,
      0x62b800, 0x52d000, 0x62d000, 0x52e800, 0x62e800, 0x618000, 0x619000, 0x61a000, 0x61a800}},
};

static const sma_t *sma(void)
{
    return &sma_kinds[ng.rom.prot - NG_PROT_SMA_KOF99];
}

/* the shift register (Razoola's: KOF '99's, MAME takes it for all) */
static unsigned sma_random(void)
{
    const unsigned old = ng.sma_rng;
    const unsigned r = old;
    const unsigned b = ((r >> 2) ^ (r >> 3) ^ (r >> 5) ^ (r >> 6) ^ (r >> 7) ^ (r >> 11) ^ (r >> 12) ^ (r >> 15)) & 1;
    ng.sma_rng = (uint16_t)((r << 1) | b);
    ng_m68k_changes++; /* not a loop to skip */
    return old;
}

static void sma_bank(unsigned v)
{
    const sma_t *k = sma();
    unsigned n = 0;
    for (int i = 0; i < 6; i++)
        n = (n << 1) | BIT(v, k->bits[i]);
    ng_set_bank_base(0x100000u + (n < k->count ? k->ofs[n] : 0));
}

/* --- PVC --------------------------------------------------------------------- */

static void pvc_write(unsigned offset, unsigned v, unsigned mask)
{
    uint16_t *r = ng.rom.cart_ram;
    r[offset] = (uint16_t)((r[offset] & ~mask) | (v & mask));
    if (offset == 0xff0)
    {
        /* a colour into its parts: (G << 8 | B), (S << 8 | R), 5 bits each */
        const unsigned pen = r[0xff0];
        const unsigned b = ((pen & 0x000f) << 1) | ((pen & 0x1000) >> 12);
        const unsigned g = ((pen & 0x00f0) >> 3) | ((pen & 0x2000) >> 13);
        const unsigned red = ((pen & 0x0f00) >> 7) | ((pen & 0x4000) >> 14);
        const unsigned s = (pen & 0x8000) >> 15;
        r[0xff1] = (uint16_t)((g << 8) | b);
        r[0xff2] = (uint16_t)((s << 8) | red);
    }
    else if (offset == 0xff4 || offset == 0xff5)
    {
        /* and back */
        const unsigned gb = r[0xff4], sr = r[0xff5];
        r[0xff6] = (uint16_t)(((gb & 0x001e) >> 1) | ((gb & 0x1e00) >> 5) | ((sr & 0x001e) << 7) |
                              ((gb & 0x0001) << 12) | ((gb & 0x0100) << 5) | ((sr & 0x0001) << 14) |
                              ((sr & 0x0100) << 7));
    }
    if (offset >= 0xff8)
    {
        const uint32_t bank = (r[0xff8] >> 8) | ((uint32_t)r[0xff9] << 8);
        r[0xff8] = (uint16_t)((r[0xff8] & 0xfe00) | 0x00a0);
        r[0xff9] &= 0x7fff;
        ng_set_bank_base(bank + 0x100000u);
    }
}

/* --- The bus ----------------------------------------------------------------- */

unsigned ng_prot_r16(unsigned a)
{
    switch (ng.rom.prot)
    {
    case NG_PROT_CT0:
        return ct0_read((a >> 1) & 0x7ffff);
    case NG_PROT_PVC:
        if (a >= 0x2fe000)
            return ng.rom.cart_ram[(a >> 1) & 0xfff];
        break;
    default:
        if (is_sma())
        {
            const sma_t *k = sma();
            if (a == 0x2fe446)
                return 0x9a37;
            if (k->rng_a && (a == k->rng_a || a == k->rng_b))
                return sma_random();
        }
        break;
    }
    return bank_word(a);
}

/* mask: the bytes written (0xffff, 0xff00, 0x00ff), v in their lanes; 0: the
 * write is the machine's own bank switch's (ng.c) */
int ng_prot_w16(unsigned a, unsigned v, unsigned mask)
{
    switch (ng.rom.prot)
    {
    case NG_PROT_CT0:
        ct0_write((a >> 1) & 0x7ffff, v);
        return 1;
    case NG_PROT_PVC:
        if (a >= 0x2fe000)
            pvc_write((a >> 1) & 0xfff, v, mask);
        return 1;
    default:
        if (is_sma() && (a & ~1u) == sma()->bank_w)
        {
            sma_bank(v);
            return 1;
        }
        return 0;
    }
}
