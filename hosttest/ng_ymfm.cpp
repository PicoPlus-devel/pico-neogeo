/*
 * The host harness's reference for the YM2610's sound: ymfm (BSD-3-Clause,
 * third_party/ymfm), today's MAME, played from the same register log as
 * ng_synth.c, at its lowest fidelity: a sample per FM sample (8 MHz / 144),
 * the SSG resampled to it.
 *
 * The mix is MAME's (neogeo.cpp): the SSG at 0.84 to both sides, the FM and
 * ADPCM at 0.98 to their side.
 */
#include "ng_ymfm.h"

#include "ymfm_opn.h"

namespace
{

class rom_intf : public ymfm::ymfm_interface
{
  public:
    const uint8_t *va = nullptr, *vb = nullptr;
    uint32_t va_size = 0, vb_size = 0;

    uint8_t ymfm_external_read(ymfm::access_class type, uint32_t address) override
    {
        if (type == ymfm::ACCESS_ADPCM_A)
            return address < va_size ? va[address] : 0;
        if (type == ymfm::ACCESS_ADPCM_B)
            return address < vb_size ? vb[address] : 0;
        return 0;
    }

    /* timer A's expiry, for CSM (the timers themselves run in ng_ym.c) */
    void timer_a() { m_engine->engine_timer_expired(0); }
};

rom_intf intf;
ymfm::ym2610 *chip;
alignas(ymfm::ym2610) unsigned char chip_mem[sizeof(ymfm::ym2610)];

inline int16_t clamp16(int32_t v)
{
    return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

unsigned keep = NG_SYNTH_ALL;

void apply(uint32_t e)
{
    if ((e = ng_synth_filter(e, keep)) == NG_SYNTH_DROP)
        return;
    const unsigned reg = NG_YM_REG(e), data = NG_YM_DATA(e);
    if (reg == NG_YM_TIMER_A)
    {
        intf.timer_a();
        return;
    }
    if (reg == NG_YM_RESET)
    {
        chip->reset();
        return;
    }
    if (reg & 0x100)
    {
        chip->write_address_hi((uint8_t)reg);
        chip->write_data_hi((uint8_t)data);
    }
    else
    {
        chip->write_address((uint8_t)reg);
        chip->write_data((uint8_t)data);
    }
}

} // namespace

extern "C" void ng_ymfm_start(const uint8_t *va, uint32_t va_size, const uint8_t *vb, uint32_t vb_size,
                              unsigned mask)
{
    keep = mask;
    intf.va = va;
    intf.va_size = va_size;
    intf.vb = vb ? vb : va;
    intf.vb_size = vb ? vb_size : va_size;
    if (chip)
        chip->~ym2610();
    chip = new (chip_mem) ymfm::ym2610(intf);
    chip->set_fidelity(ymfm::OPN_FIDELITY_MIN);
    chip->reset();
}

extern "C" int ng_ymfm_frame(const ng_ym_log_t *log, int16_t *out)
{
    int e = 0;
    for (int s = 0; s < log->samples; s++)
    {
        while (e < log->n && (int)NG_YM_SAMPLE(log->entry[e]) <= s)
            apply(log->entry[e++]);
        ymfm::ym2610::output_data o;
        chip->generate(&o, 1);
        const int32_t ssg = o.data[2] * 84 / 100;
        out[2 * s] = clamp16(ssg + o.data[0] * 98 / 100);
        out[2 * s + 1] = clamp16(ssg + o.data[1] * 98 / 100);
    }
    while (e < log->n)
        apply(log->entry[e++]);
    return log->samples;
}
