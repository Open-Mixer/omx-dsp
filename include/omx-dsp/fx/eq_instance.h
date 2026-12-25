/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
 *
 * eq_instance.h — the console's channel EQ as a plugin instance: ONE shim over the native EQ
 * stage (`OMX_STAGE_EQ`, mix_lane.h), with the band count a COMPILE-TIME constant, and no format
 * in it.
 *
 * Moved unchanged from the OpenMixer engine's eq_lv2.h, the strip EQ anchor of the instance headers (omx-plugins' delay_instance.h's shape): the
 * includes now name the library's own headers (`omx_biquad_cascade` is biquad.h's, the travels
 * definitions.h's), and the control-word processing eq_lv2.c's run() did is here as
 * omx_eq_lv2_set_controls(), so a shell carries ports across its host boundary and nothing
 * more. The `omx_eq_lv2_*` names are kept, as omx-plugins' delay_instance.h keeps `omx_delay_lv2_*`.
 *
 * Decision: LV2 has no variable
 * port count, so the EQ ships as THREE bundles — omx-eq8, omx-eq16, omx-eq32 — from this one
 * file, `-DOMX_EQ_LV2_BANDS=8|16|32` at the three `cc` lines in package.json. There are no three
 * copies of the code; there are three numbers.
 *
 * ## What it mirrors, exactly
 *
 * On the desk the EQ is not a struct of its own: `eqCoeffs` (core/src/eq.ts) turns the strip's
 * `EqState` into an ordered coefficient bank and mix_lane.h runs `omx_biquad_cascade` over it
 * with a per-leg state whose slot i belongs to bank entry i. This core rebuilds that bank the
 * same way, from the same model, in the same order:
 *
 *   - N parametric BANDS, each {type, freq, gain, Q, on} — the `EqBand` quintet, with the type
 *     enum in `EQ_BAND_TYPES` order (bell, lowShelf, highShelf, notch, allpass1, allpass2) and the ranges of
 *     `EQ_FREQ_RANGE` / `EQ_GAIN_RANGE` / `EQ_Q_RANGE` (a notch's Q reaches `EQ_NOTCH_Q_RANGE`,
 *     as `clampEqQFor` allows). A band that is `on: false` is NOT in the bank (the desk drops
 *     it and the slots close up, exactly as here); a band that is on but IDENTITY (a
 *     gain-carrying shape at exactly 0 dB, `eqBandIsIdentity`) is in the bank at its position
 *     and PARKED (`enabled = 0`) — the cascade skips it, bit for bit as if it never existed.
 *   - then the HPF and the LPF — `PassFilter` {on, freq, slope 12|24}, one or two Butterworth
 *     sections each (`butterworthSlopeQs`), always enabled when on, appended after the bands.
 *   - the whole-EQ `on`: off means an EMPTY bank (`eq_on = 0` on the desk), a wire.
 *
 * The section design is mix_eq_design.h, the C twin of `rbjSection`; the applier is
 * mix_dsp.h's `omx_biquad_cascade`, the very function the desk runs — this file adds a bank
 * builder and nothing that touches a sample. eq_lv2.test.c holds the oracle: the audio out of
 * this core is BIT-IDENTICAL to the native lane (`omx_lane_stages`, OMX_STAGE_EQ) over the same
 * bank at 192 kHz, for each of the three band counts.
 *
 * ## The one place the shim is wider than a strip
 *
 * The desk's cascade caps at `OMX_EQ_MAX_BANDS` (24) sections per strip; omx-eq32 carries up to
 * 32 + 4 pass sections. `omx_biquad_cascade` is band-OUTER, so running it over the bank in
 * chunks of at most 24 sections is the same arithmetic in the same order as one call would be —
 * the chunking is a loop around the applier, not a second applier, and the oracle proves it
 * against a chunk-free reference.
 *
 * ## Where the maths runs
 *
 * A section is redesigned only when one of its parameters MOVED since the last design (a
 * dragged knob redesigns one section per cycle; a static plugin redesigns nothing). The design
 * is a handful of `exp`/`cos`/`sqrt` — pure, allocation-free, no lock, no I/O — which is what
 * `lv2:hardRTCapable` asks for. The desk designs on its control thread because it has one; a
 * plugin's control words arrive on its ports.
 */
/**
 * @file eq_instance.h
 * @brief the console's channel EQ as a plugin instance: ONE shim over the native EQ stage (`OMX_STAGE_EQ`, mix_lane.h), with the band count a COMPILE-TIME constant, and no format in it.
 */
#ifndef OMX_DSP_FX_EQ_INSTANCE_H
#define OMX_DSP_FX_EQ_INSTANCE_H

#include <string.h>

#include <omx-dsp/biquad.h>
#include <omx-dsp/definitions.h>
#include <omx-dsp/eq_defaults.h>
#include <omx-dsp/eq_design.h>
#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/param.h>
#include <omx-dsp/port_int.h>
#include <omx-dsp/sample.h>

/* The band count, a compile-time constant: OMX_EQ_INSTANCE_BANDS, one of the contract's
 * EQ_BAND_COUNTS variants (eq8, eq16, eq32), the eq8 one unless the build names another
 * (`-DOMX_EQ_INSTANCE_BANDS=OMX_EQ_BAND_COUNTS_EQ16_MAX`). OMX_EQ_LV2_BANDS, the mono core's name
 * for the same number, follows it; a build that names only OMX_EQ_LV2_BANDS sets both. */
#if !defined(OMX_EQ_INSTANCE_BANDS) && !defined(OMX_EQ_LV2_BANDS)
/** The face's band count: one of the contract's EQ_BAND_COUNTS variants (8, 16 or 32), eq8 unless the build names another. */
#define OMX_EQ_INSTANCE_BANDS OMX_EQ_BAND_COUNTS_EQ8_MAX
#endif
#ifndef OMX_EQ_LV2_BANDS
/** The mono core's name for the same band count as OMX_EQ_INSTANCE_BANDS. */
#define OMX_EQ_LV2_BANDS OMX_EQ_INSTANCE_BANDS
#endif
#ifndef OMX_EQ_INSTANCE_BANDS
/** The face's band count, from a build that named only OMX_EQ_LV2_BANDS. */
#define OMX_EQ_INSTANCE_BANDS OMX_EQ_LV2_BANDS
#endif
_Static_assert(OMX_EQ_INSTANCE_BANDS == OMX_EQ_LV2_BANDS, "one band count for the face and its mono core");
_Static_assert(OMX_EQ_INSTANCE_BANDS == OMX_EQ_BAND_COUNTS_EQ8_MAX || OMX_EQ_INSTANCE_BANDS == OMX_EQ_BAND_COUNTS_EQ16_MAX ||
                   OMX_EQ_INSTANCE_BANDS == OMX_EQ_BAND_COUNTS_EQ32_MAX,
               "the band count is one of the contract's EQ_BAND_COUNTS variants");

/** The band type enum, in `EQ_BAND_TYPES` order: the integer a host sees on the type port. */
enum omx_eq_lv2_type {
  OMX_EQ_LV2_PEAKING = OMX_EQ_BAND_TYPES_PEAKING,
  OMX_EQ_LV2_LOWSHELF = OMX_EQ_BAND_TYPES_LOW_SHELF,
  OMX_EQ_LV2_HIGHSHELF = OMX_EQ_BAND_TYPES_HIGH_SHELF,
  OMX_EQ_LV2_NOTCH = OMX_EQ_BAND_TYPES_NOTCH,
  OMX_EQ_LV2_ALLPASS1 = OMX_EQ_BAND_TYPES_ALLPASS1,
  OMX_EQ_LV2_ALLPASS2 = OMX_EQ_BAND_TYPES_ALLPASS2,
};
/** How many band types there are: a type word at or above it reads as the default type. */
#define OMX_EQ_LV2_TYPE_COUNT ((int)OMX_EQ_BAND_TYPES_COUNT)

/** The pass-filter slopes, dB/oct, in core's `FILTER_SLOPES` order: the two members a slope port
 * offers. 24 selects the two-section Butterworth. */
enum omx_eq_lv2_slope {
  OMX_EQ_LV2_SLOPE_12 = OMX_FILTER_SLOPES_12,
  OMX_EQ_LV2_SLOPE_24 = OMX_FILTER_SLOPES_24,
};

/* The declared travels are `@freemixer/declarations`' EQ_FREQ_RANGE, EQ_GAIN_RANGE, EQ_Q_RANGE,
 * EQ_NOTCH_Q_RANGE, HPF_FREQ_RANGE and LPF_FREQ_RANGE, read as the generated
 * OMX_<NAME>_MIN/_MAX of definitions.h (dsp-primitives §7's scalar door) — this face types
 * none of them (audit 2026-09-29 C-1). */

/** The pass filters' share of the bank: two Butterworth sections each for the HPF and the LPF. */
#define OMX_EQ_LV2_PASS_SECTIONS 4u
/** The bank's capacity, sections: every band plus OMX_EQ_LV2_PASS_SECTIONS. */
#define OMX_EQ_LV2_SECTIONS ((uint32_t)OMX_EQ_LV2_BANDS + OMX_EQ_LV2_PASS_SECTIONS)

/** Zero intentional latency: a biquad cascade has group delay and no delay line. */
#define OMX_EQ_LV2_LATENCY_FRAMES 0

/** One band as the host last set it — the desk's `EqBand`, minus the id and the label. */
struct omx_eq_lv2_band {
  int type;        /**< The shape, an ::omx_eq_lv2_type value. */
  float freq_hz;   /**< The centre or corner, Hz, inside EQ_FREQ_RANGE. */
  float gain_db;   /**< The gain, dB, inside EQ_GAIN_RANGE; meaningless for a notch or an all-pass. */
  float q;         /**< The Q, inside EQ_Q_RANGE (EQ_NOTCH_Q_RANGE for a notch). */
  int on;          /**< 1 when the band is in the bank, 0 when dropped from it. */
  float coeffs[5]; /**< The section designed for the four above at the core's rate: b0 b1 b2 a1 a2. */
  int designed;    /**< 0 until the first design, 1 once `coeffs` is valid. */
};

/** One pass filter (the HPF or the LPF) as the host last set it: one or two Butterworth sections. */
struct omx_eq_lv2_pass {
  int on;             /**< 1 when the filter is in the bank. */
  float freq_hz;      /**< The corner, Hz, inside HPF_FREQ_RANGE or LPF_FREQ_RANGE. */
  int slope_24;       /**< 1 for 24 dB/oct (two sections), 0 for 12 dB/oct (one). */
  float coeffs[2][5]; /**< The designed sections, `sections` of them valid. */
  uint32_t sections;  /**< How many sections the slope takes: 1 or 2. */
  int designed;       /**< 0 until the first design, 1 once `coeffs` is valid. */
};

/** The mono EQ core: the bands and pass filters as set, the bank assembled from them, and the
 * cascade's state. One per leg; the caller owns it and nothing in it is shared between threads. */
struct omx_eq_lv2 {
  double rate;                                   /**< The sample rate the sections are designed at, Hz. */
  int on;                                        /**< The whole-EQ switch: 0 publishes an empty bank. */
  struct omx_eq_lv2_band band[OMX_EQ_LV2_BANDS]; /**< The parametric bands, in port order. */
  struct omx_eq_lv2_pass hpf;                    /**< The high-pass filter. */
  struct omx_eq_lv2_pass lpf;                    /**< The low-pass filter. */

  uint32_t count;                                /**< The published bank's length, sections, at most OMX_EQ_LV2_SECTIONS. */
  float coeffs[OMX_EQ_LV2_SECTIONS][5];          /**< The published bank: the bands that are on, then the pass sections. */
  uint8_t enabled[OMX_EQ_LV2_SECTIONS];          /**< Per bank entry, 0 for a parked identity band the cascade skips. */
  int dirty;                                     /**< 1 when a control moved since the bank was last assembled. */

  float state[OMX_EQ_LV2_SECTIONS][4];           /**< The cascade's history, one 4-word slot per bank entry, aligned with `coeffs`. */
};

/** @brief `clampEqQFor`: a notch may go ultra-narrow; every other shape keeps `EQ_Q_RANGE`.
 * @param type The band's shape, an ::omx_eq_lv2_type value.
 * @param q The Q asked for; a NaN reads as the floor.
 * @return The Q inside EQ_NOTCH_Q_RANGE for a notch, inside EQ_Q_RANGE for every other shape.
 * @twin clampEqQFor
 * @thread audio
 */
static inline float omx_eq_lv2_clamp_q(int type, float q) {
  return type == OMX_EQ_LV2_NOTCH ? omx_clampf(q, OMX_EQ_NOTCH_Q_RANGE_MIN, OMX_EQ_NOTCH_Q_RANGE_MAX)
                                  : omx_clampf(q, OMX_EQ_Q_RANGE_MIN, OMX_EQ_Q_RANGE_MAX);
}

/** @brief `bandHasGain` ∧ gain == 0 → `eqBandIsIdentity`: present in the bank, parked.
 * @param b The band.
 * @return 1 when the band is a gain-carrying shape at exactly 0 dB, else 0.
 * @thread audio */
static inline int omx_eq_lv2_band_is_identity(const struct omx_eq_lv2_band *b) {
  return b->type != OMX_EQ_LV2_NOTCH && b->type != OMX_EQ_LV2_ALLPASS1 && b->type != OMX_EQ_LV2_ALLPASS2 &&
         b->gain_db == 0.0f;
}

#undef OMX_CONTRACT_STAGE
#define OMX_CONTRACT_STAGE "eq-lv2/kind"
/** @brief The design kind of a band type.
 * @param type An ::omx_eq_lv2_type value; anything else designs as a bell.
 * @return The eq_design.h kind the type is designed with.
 * @pre none (a type outside ::omx_eq_lv2_type designs as a bell).
 * @post `kind-is-designed`: one of the six kinds the bank designs (peaking, the two shelves, notch, the two allpasses).
 * @thread audio */
static inline enum omx_eq_kind omx_eq_lv2_kind(int type) {
  enum omx_eq_kind k;
  switch (type) {
    case OMX_EQ_LV2_LOWSHELF: k = OMX_EQ_LOWSHELF; break;
    case OMX_EQ_LV2_HIGHSHELF: k = OMX_EQ_HIGHSHELF; break;
    case OMX_EQ_LV2_NOTCH: k = OMX_EQ_NOTCH; break;
    case OMX_EQ_LV2_ALLPASS1: k = OMX_EQ_ALLPASS1; break;
    case OMX_EQ_LV2_ALLPASS2: k = OMX_EQ_ALLPASS2; break;
    case OMX_EQ_LV2_PEAKING:
    default: k = OMX_EQ_PEAKING; break;
  }
  OMX_POST(k == OMX_EQ_PEAKING || k == OMX_EQ_LOWSHELF || k == OMX_EQ_HIGHSHELF || k == OMX_EQ_NOTCH ||
               k == OMX_EQ_ALLPASS1 || k == OMX_EQ_ALLPASS2,
           "kind-is-designed");
  return k;
}
#undef OMX_CONTRACT_STAGE

/** @brief A fresh core at `rate`: the desk's flat default is not assumed — every band is OFF until the
 * host sets it (the TTL's defaults are what a host racks it with), the pass filters are off,
 * and the whole EQ is on. A freshly racked instance is therefore a wire.
 * @param e The core; every word of it is written.
 * @param rate The sample rate, Hz, above 0.
 * @thread audio */
static inline void omx_eq_lv2_init(struct omx_eq_lv2 *e, double rate) {
  memset(e, 0, sizeof *e);
  e->rate = rate;
  e->on = 1;
  e->dirty = 1;
}

/** @brief `activate`: the history is cleared, the design is kept.
 * @param e The core.
 * @thread audio */
static inline void omx_eq_lv2_reset_state(struct omx_eq_lv2 *e) {
  memset(e->state, 0, sizeof e->state);
}

#undef OMX_CONTRACT_STAGE
#define OMX_CONTRACT_STAGE "eq-lv2/set-band"
/** @brief Set band `i` from the host's four words plus its switch. Clamps to the declared ranges
 * (`clampEqFreq`/`clampEqGain`/`clampEqQFor`) and redesigns the section only if something
 * moved. A foreign host may write NaN or ±Inf: freq
 * and Q read a NaN as the floor (omx_clampf), the gain reads any non-finite word as 0 dB
 * (omx_clamp_or) — primitives row 23.
 * @param e The core.
 * @param i The band, 0 to OMX_EQ_LV2_BANDS - 1; a band beyond is refused and nothing changes.
 * @param type The shape, an ::omx_eq_lv2_type value; outside them, a bell.
 * @param freq_hz The centre, Hz, clamped into EQ_FREQ_RANGE.
 * @param gain_db The gain, dB, clamped into EQ_GAIN_RANGE.
 * @param q The Q, clamped by omx_eq_lv2_clamp_q().
 * @param on Non-zero puts the band in the bank.
 * @return 1 when a word moved and the bank must be rebuilt, 0 when nothing changed or `i` is out of range.
 * @pre `e->rate` is above 0.
 * @post The band's centre, gain and Q are inside their declared ranges and its coefficients are finite.
 * @thread audio */
static inline int omx_eq_lv2_set_band(struct omx_eq_lv2 *e, uint32_t i, int type, float freq_hz,
                                      float gain_db, float q, int on) {
  OMX_PRE(e->rate > 0.0, "rate-positive");
  if (i >= (uint32_t)OMX_EQ_LV2_BANDS) return 0;
  struct omx_eq_lv2_band *b = &e->band[i];
  if (type < 0 || type >= OMX_EQ_LV2_TYPE_COUNT) type = OMX_EQ_LV2_PEAKING;
  freq_hz = omx_clampf(freq_hz, OMX_EQ_FREQ_RANGE_MIN, OMX_EQ_FREQ_RANGE_MAX);
  gain_db = omx_clamp_or(gain_db, OMX_EQ_GAIN_RANGE_MIN, OMX_EQ_GAIN_RANGE_MAX, 0.0f);
  q = omx_eq_lv2_clamp_q(type, q);
  on = on ? 1 : 0;
  const int moved = !b->designed || b->type != type || b->freq_hz != freq_hz ||
                    b->gain_db != gain_db || b->q != q;
  const int switched = b->on != on;
  if (!moved && !switched) return 0;
  b->type = type;
  b->freq_hz = freq_hz;
  b->gain_db = gain_db;
  b->q = q;
  b->on = on;
  if (moved) {
    omx_eq_design_f(omx_eq_lv2_kind(type), freq_hz, q, gain_db, e->rate, b->coeffs);
    b->designed = 1;
  }
  e->dirty = 1;
  OMX_POST(b->freq_hz >= OMX_EQ_FREQ_RANGE_MIN && b->freq_hz <= OMX_EQ_FREQ_RANGE_MAX,
           "freq-inside-declared-range");
  OMX_POST(b->gain_db >= OMX_EQ_GAIN_RANGE_MIN && b->gain_db <= OMX_EQ_GAIN_RANGE_MAX,
           "gain-inside-declared-range");
  OMX_POST(b->q >= OMX_EQ_Q_RANGE_MIN && b->q <= OMX_EQ_NOTCH_Q_RANGE_MAX, "q-inside-declared-range");
  OMX_POST(omx_block_finite(b->coeffs, 5u), "finite-coeffs");
  return 1;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "eq-lv2/set-pass"
/** @brief Set one pass filter from the host's words, redesigning its sections only when a word moved.
 * @param e The core.
 * @param pf The filter, `e->hpf` or `e->lpf`.
 * @param kind OMX_EQ_HIGHPASS or OMX_EQ_LOWPASS.
 * @param lo The corner's floor, Hz.
 * @param hi The corner's ceiling, Hz, above `lo`.
 * @param on Non-zero puts the filter in the bank.
 * @param freq_hz The corner, Hz, clamped into [`lo`, `hi`].
 * @param slope_24 Non-zero for 24 dB/oct (two sections), 0 for 12 dB/oct (one).
 * @return 1 when a word moved and the bank must be rebuilt, else 0.
 * @pre `e->rate` is above 0 and `lo` is below `hi`.
 * @post The corner is inside [`lo`, `hi`], the filter has one or two sections, and their coefficients are finite.
 * @thread audio */
static inline int omx_eq_lv2_set_pass(struct omx_eq_lv2 *e, struct omx_eq_lv2_pass *pf,
                                      enum omx_eq_kind kind, float lo, float hi, int on,
                                      float freq_hz, int slope_24) {
  OMX_PRE(e->rate > 0.0 && lo < hi, "rate-positive-and-range-ordered");
  freq_hz = omx_clampf(freq_hz, lo, hi);
  on = on ? 1 : 0;
  slope_24 = slope_24 ? 1 : 0;
  const int moved = !pf->designed || pf->freq_hz != freq_hz || pf->slope_24 != slope_24;
  const int switched = pf->on != on;
  if (!moved && !switched) return 0;
  pf->on = on;
  pf->freq_hz = freq_hz;
  pf->slope_24 = slope_24;
  if (moved) {
    double qs[2];
    pf->sections = omx_eq_butterworth_qs(slope_24, qs);
    for (uint32_t s = 0; s < pf->sections; s++)
      omx_eq_design_f(kind, freq_hz, qs[s], 0.0, e->rate, pf->coeffs[s]);
    pf->designed = 1;
  }
  e->dirty = 1;
  OMX_POST(pf->freq_hz >= lo && pf->freq_hz <= hi, "cutoff-inside-declared-range");
  OMX_POST(pf->sections == 1u || pf->sections == 2u, "one-or-two-sections");
  OMX_POST(omx_block_finite(pf->coeffs[0], 5u * pf->sections), "finite-coeffs");
  return 1;
}
#undef OMX_CONTRACT_STAGE

/** @brief The HPF: `clampFilterFreq('hpf')`, `HPF_FREQ_RANGE`.
 * @param e The core.
 * @param on Non-zero puts the filter in the bank.
 * @param freq_hz The corner, Hz, clamped into HPF_FREQ_RANGE.
 * @param slope_24 Non-zero for 24 dB/oct, 0 for 12 dB/oct.
 * @return 1 when a word moved and the bank must be rebuilt, else 0.
 * @thread audio */
static inline int omx_eq_lv2_set_hpf(struct omx_eq_lv2 *e, int on, float freq_hz, int slope_24) {
  return omx_eq_lv2_set_pass(e, &e->hpf, OMX_EQ_HIGHPASS, OMX_HPF_FREQ_RANGE_MIN, OMX_HPF_FREQ_RANGE_MAX,
                             on, freq_hz, slope_24);
}

/** @brief The LPF: `clampFilterFreq('lpf')`, `LPF_FREQ_RANGE`.
 * @param e The core.
 * @param on Non-zero puts the filter in the bank.
 * @param freq_hz The corner, Hz, clamped into LPF_FREQ_RANGE.
 * @param slope_24 Non-zero for 24 dB/oct, 0 for 12 dB/oct.
 * @return 1 when a word moved and the bank must be rebuilt, else 0.
 * @thread audio */
static inline int omx_eq_lv2_set_lpf(struct omx_eq_lv2 *e, int on, float freq_hz, int slope_24) {
  return omx_eq_lv2_set_pass(e, &e->lpf, OMX_EQ_LOWPASS, OMX_LPF_FREQ_RANGE_MIN, OMX_LPF_FREQ_RANGE_MAX,
                             on, freq_hz, slope_24);
}

/** @brief The whole-EQ switch (`EqState.on`).
 * @param e The core.
 * @param on Non-zero engages the EQ; 0 makes it a wire.
 * @return 1 when the switch moved and the bank must be rebuilt, else 0.
 * @thread audio */
static inline int omx_eq_lv2_set_on(struct omx_eq_lv2 *e, int on) {
  on = on ? 1 : 0;
  if (e->on == on) return 0;
  e->on = on;
  e->dirty = 1;
  return 1;
}

#define OMX_CONTRACT_STAGE "eq-lv2/publish"
/** @brief `eqCoeffs`: assemble the bank from the bands and the pass filters, in that order, dropping
 * `on: false` bands and parking identity ones. Idempotent; a no-op unless a control moved.
 * @param e The core.
 * @post The bank is within OMX_EQ_LV2_SECTIONS and finite; an EQ that is off has an empty bank.
 * @thread audio */
static inline void omx_eq_lv2_publish(struct omx_eq_lv2 *e) {
  if (!e->dirty) return;
  e->dirty = 0;
  uint32_t k = 0;
  if (!e->on) {
    e->count = 0;
    OMX_POST(e->count == 0u, "off-is-an-empty-bank");
    return;
  }
  for (uint32_t i = 0; i < (uint32_t)OMX_EQ_LV2_BANDS; i++) {
    const struct omx_eq_lv2_band *b = &e->band[i];
    if (!b->on || !b->designed) continue;
    memcpy(e->coeffs[k], b->coeffs, sizeof b->coeffs);
    e->enabled[k] = omx_eq_lv2_band_is_identity(b) ? 0u : 1u;
    k++;
  }
  const struct omx_eq_lv2_pass *pfs[2] = {&e->hpf, &e->lpf};
  for (int p = 0; p < 2; p++) {
    if (!pfs[p]->on || !pfs[p]->designed) continue;
    for (uint32_t s = 0; s < pfs[p]->sections; s++) {
      memcpy(e->coeffs[k], pfs[p]->coeffs[s], sizeof pfs[p]->coeffs[s]);
      e->enabled[k] = 1u;
      k++;
    }
  }
  e->count = k;
  OMX_POST(e->count <= OMX_EQ_LV2_SECTIONS, "bank-within-capacity");
  OMX_POST(omx_block_finite(e->coeffs[0], 5u * e->count), "finite-bank");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "eq-lv2/process"
/**
 * @brief ONE block, in place over `buf`: the published bank through `omx_biquad_cascade`, the desk's
 * applier, in chunks of at most `OMX_EQ_MAX_BANDS` sections (see the header note — band-outer,
 * so a chunked walk IS the unchunked walk). An empty bank leaves every sample untouched.
 * @param e The core; its bank is published first.
 * @param buf `n` samples, read and written in place.
 * @param n The block length, samples.
 * @pre `buf` is finite while the EQ is on, and the bank is within OMX_EQ_LV2_SECTIONS.
 * @post While the EQ is on, `buf` is finite; the cascade's state is finite.
 * @thread audio
 */
static inline void omx_eq_lv2_process(struct omx_eq_lv2 *e, float *buf, uint32_t n) {
  OMX_PRE(!e->on || omx_block_finite(buf, n), "finite-in");
  omx_eq_lv2_publish(e);
  OMX_PRE(e->count <= OMX_EQ_LV2_SECTIONS, "bank-within-capacity");
  for (uint32_t b0 = 0; b0 < e->count; b0 += OMX_EQ_MAX_BANDS) {
    const uint32_t nb = e->count - b0 > OMX_EQ_MAX_BANDS ? OMX_EQ_MAX_BANDS : e->count - b0;
    omx_biquad_cascade(buf, n, nb, (const float (*)[5])&e->coeffs[b0], &e->enabled[b0],
                       &e->state[b0]);
  }
  OMX_POST(!e->on || omx_block_finite(buf, n), "finite-out");
  OMX_POST(omx_block_finite(e->state[0], 4u * e->count), "finite-state");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "eq-lv2/run"
/** @brief The LV2 face: `in` to `out` (they may alias — an in-place host is fine). While the EQ is on, a
 * word of `in` that no sound can be counts as 0 (sample.h); an EQ that is off copies every word as it is.
 * @param e The core.
 * @param in `n` input samples.
 * @param out `n` output samples, may be `in`.
 * @param n The block length, samples.
 * @pre Both ports are connected (non-null).
 * @post While the EQ is on, `out` is finite.
 * @thread audio */
static inline void omx_eq_lv2_run(struct omx_eq_lv2 *e, const float *in, float *out, uint32_t n) {
  OMX_PRE(in != NULL && out != NULL, "ports-connected");
  if (out != in) memmove(out, in, n * sizeof(float));
  if (e->on) omx_sample_clean_block(out, n);
  omx_eq_lv2_process(e, out, n);
  OMX_POST(!e->on || omx_block_finite(out, n), "finite-out");
}
#undef OMX_CONTRACT_STAGE

/* ---- the control words: eq_lv2.c's run(), without the LV2 face -------------------------------- */

/* The defaults a word reads when its port is not connected (eq_lv2.c's `ctl(…, dflt)` arguments),
 * all declared in data/kernels/eq.json: the pass filters' corners, a band's gain and Q, all off. A band's
 * type and centre are the one default rule for a bank of OMX_EQ_LV2_BANDS bands (eq_defaults.h:
 * omx_eq_default_type, omx_eq_default_centres). */
/** The HPF corner an unconnected port reads, Hz: EQ_PASS_FILTER_DEFAULTS. */
#define OMX_EQ_LV2_HPF_FREQ_DEFAULT ((float)OMX_EQ_PASS_FILTER_DEFAULTS_HPF_FREQ_HZ)
/** The LPF corner an unconnected port reads, Hz: EQ_PASS_FILTER_DEFAULTS. */
#define OMX_EQ_LV2_LPF_FREQ_DEFAULT ((float)OMX_EQ_PASS_FILTER_DEFAULTS_LPF_FREQ_HZ)
/** The band gain an unconnected port reads, dB: EQ_BAND_DEFAULTS. */
#define OMX_EQ_LV2_BAND_GAIN_DEFAULT ((float)OMX_EQ_BAND_DEFAULTS_GAIN_DB)
/** The band Q an unconnected port reads: EQ_BAND_DEFAULTS. */
#define OMX_EQ_LV2_BAND_Q_DEFAULT ((float)OMX_EQ_BAND_DEFAULTS_Q)

/** @brief Band `i`'s default centre in a bank of OMX_EQ_LV2_BANDS bands, Hz: omx_eq_default_centres(). Run only
 * for an unconnected frequency port, so a plugin host (every port connected) never pays for it.
 * @param i The band, 0 to OMX_EQ_LV2_BANDS - 1.
 * @return The centre, Hz; EQ_FREQ_RANGE's floor when the default rule has no table for the count.
 * @thread audio */
static inline float omx_eq_lv2_band_freq_default(uint32_t i) {
  float centres[OMX_EQ_LV2_BANDS];
  return omx_eq_default_centres((unsigned)OMX_EQ_LV2_BANDS, centres) == (unsigned)OMX_EQ_LV2_BANDS
             ? centres[i] : (float)OMX_EQ_FREQ_RANGE_MIN;
}

/** The words of one cycle, in the port layout's order (eq_lv2.c): the whole-EQ switch, the HPF
 * triple, the LPF triple, then N band quintets in `EqBand` order. A NULL word is an unconnected
 * port and reads its default. */
struct omx_eq_lv2_controls {
  const float *on;                        /**< The whole-EQ switch. */
  const float *hpf_on;                    /**< The HPF switch. */
  const float *hpf_freq;                  /**< The HPF corner, Hz. */
  const float *hpf_slope;                 /**< The HPF slope, a FILTER_SLOPES id. */
  const float *lpf_on;                    /**< The LPF switch. */
  const float *lpf_freq;                  /**< The LPF corner, Hz. */
  const float *lpf_slope;                 /**< The LPF slope, a FILTER_SLOPES id. */
  const float *band[OMX_EQ_LV2_BANDS][5]; /**< Per band: type, centre (Hz), gain (dB), Q, switch. */
};

/** @brief A float word, or its default when unconnected.
 * @param w The port, null when unconnected.
 * @param dflt The value an unconnected port reads.
 * @return The word.
 * @thread audio */
static inline float omx_eq_lv2_word(const float *w, float dflt) { return w ? *w : dflt; }

/** @brief A switch word: on above one half.
 * @param w The port, null when unconnected.
 * @param dflt The switch an unconnected port reads.
 * @return 1 or 0.
 * @thread audio */
static inline int omx_eq_lv2_word_on(const float *w, int dflt) { return w ? (*w > 0.5f) : dflt; }

/** @brief An integer word (a slope, a band type): omx_port_int() of the word, its default when unconnected.
 * @param w The port, null when unconnected.
 * @param lo The smallest id the word may read as.
 * @param hi The largest id the word may read as.
 * @param dflt The id read when the port is unconnected or the word is outside [`lo`, `hi`].
 * @return An id inside [`lo`, `hi`].
 * @thread audio */
static inline int omx_eq_lv2_word_int(const float *w, int lo, int hi, int dflt) {
  return w ? omx_port_int(*w, lo, hi, dflt) : dflt;
}

#define OMX_CONTRACT_STAGE "eq-lv2/set-controls"
/** @brief eq_lv2.c's run() up to the cascade: every control word handed to the setters, which clamp and
 * redesign only what moved. No allocation, no lock, no I/O.
 * @param e The core.
 * @param c The cycle's words; a null word reads its default.
 * @pre `rate-positive`: the core was initialised at a rate above 0.
 * @post `switches-follow-the-words`: the EQ's and the pass filters' switches are the cycle's.
 * @thread audio */
static inline void omx_eq_lv2_set_controls(struct omx_eq_lv2 *e, const struct omx_eq_lv2_controls *c) {
  OMX_PRE(e->rate > 0.0, "rate-positive");
  omx_eq_lv2_set_on(e, omx_eq_lv2_word_on(c->on, 1));
  omx_eq_lv2_set_hpf(e, omx_eq_lv2_word_on(c->hpf_on, 0), omx_eq_lv2_word(c->hpf_freq, OMX_EQ_LV2_HPF_FREQ_DEFAULT),
                     omx_eq_lv2_word_int(c->hpf_slope, OMX_EQ_LV2_SLOPE_12, OMX_EQ_LV2_SLOPE_24,
                                         OMX_EQ_LV2_SLOPE_12) >= OMX_EQ_LV2_SLOPE_24);
  omx_eq_lv2_set_lpf(e, omx_eq_lv2_word_on(c->lpf_on, 0), omx_eq_lv2_word(c->lpf_freq, OMX_EQ_LV2_LPF_FREQ_DEFAULT),
                     omx_eq_lv2_word_int(c->lpf_slope, OMX_EQ_LV2_SLOPE_12, OMX_EQ_LV2_SLOPE_24,
                                         OMX_EQ_LV2_SLOPE_12) >= OMX_EQ_LV2_SLOPE_24);
  for (uint32_t i = 0; i < (uint32_t)OMX_EQ_LV2_BANDS; i++) {
    const float *const *b = c->band[i];
    omx_eq_lv2_set_band(e, i,
                        omx_eq_lv2_word_int(b[0], OMX_EQ_LV2_PEAKING, OMX_EQ_LV2_TYPE_COUNT - 1,
                                            omx_eq_default_type(i, (unsigned)OMX_EQ_LV2_BANDS)),
                        omx_eq_lv2_word(b[1], b[1] ? 0.0f : omx_eq_lv2_band_freq_default(i)),
                        omx_eq_lv2_word(b[2], OMX_EQ_LV2_BAND_GAIN_DEFAULT),
                        omx_eq_lv2_word(b[3], OMX_EQ_LV2_BAND_Q_DEFAULT), omx_eq_lv2_word_on(b[4], 0));
  }
  OMX_POST(e->on == omx_eq_lv2_word_on(c->on, 1) && e->hpf.on == omx_eq_lv2_word_on(c->hpf_on, 0) &&
               e->lpf.on == omx_eq_lv2_word_on(c->lpf_on, 0),
           "switches-follow-the-words");
}
#undef OMX_CONTRACT_STAGE

/* ---- the instance face: init, resolve, run, latency -------------------------------------------- */

/*
 * The EQ as every instance face is shaped: a STEREO
 * instance of two of the mono cores above, fed the same controls, so a plugin binding generated
 * from the contract calls it with no hand-written map. omx_eq_instance_resolve() takes the eq
 * kernel's contract controls in their declared order and user units: the HPF's switch, corner (Hz)
 * and slope (a FILTER_SLOPES id, 12 or 24 dB/oct), the LPF's three, then, once per band
 * (OMX_EQ_INSTANCE_BANDS of each), the type (an EQ_BAND_TYPES index), the centre (Hz), the gain
 * (dB), the Q and the band's switch. The contract's notchQ is q's travel while the band is a notch
 * (omx_eq_lv2_clamp_q), no argument of its own. The whole-EQ `on` is the face's `bypass`.
 *
 * Every travel is clamped into its declared range, a non-finite word reading as the declared
 * default (the pass filters' corners EQ_PASS_FILTER_DEFAULTS, a band's gain and Q
 * EQ_BAND_DEFAULTS, its centre the default rule for the band count (eq_defaults.h)); a switch, slope or
 * type outside its ids reads as its declared default (off, 12 dB/oct, bell). The setters redesign a
 * section only when it moved. Bypass empties the bank (a wire); the section histories are kept
 * across it, as the mono core keeps them. LATENCY IS ZERO.
 */

/** The face's channel count: a stereo pair, one mono core per leg. */
#define OMX_EQ_INSTANCE_CHANNELS 2
/** The frames of latency the face introduces: none. */
#define OMX_EQ_INSTANCE_LATENCY_FRAMES 0.0f

/** One instance: a mono core per leg, the same controls on both. */
typedef struct {
  float sr;                 /**< The sample rate the instance is bound to, Hz. */
  struct omx_eq_lv2 leg[2]; /**< The left and right cores. */
  int ready;                /**< 1 after a successful omx_eq_instance_init(); 0 makes run() the identity. */
} OmxEqInstance;

/** @brief Bind an instance to its rate: both legs fresh, every band and filter off, the EQ engaged, a
 * wire. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, one the console declares.
 * @return 1 when usable, 0 when not: a rate the console does not declare is refused and run() is the identity.
 * @thread control */
static inline int omx_eq_instance_init(OmxEqInstance *s, float sr) {
  if (!omx_instance_bind(s, sizeof(*s), sr)) return 0;
  s->sr = sr;
  omx_eq_lv2_init(&s->leg[0], (double)sr);
  omx_eq_lv2_init(&s->leg[1], (double)sr);
  s->ready = 1;
  return 1;
}

/** @brief A switch: 0 or 1, any other value the declared default.
 * @param v The host's word.
 * @param dflt The declared default, 0 or 1.
 * @return 0 or 1.
 * @thread audio */
static inline int omx_eq_instance_switch(int v, int dflt) { return v == 0 || v == 1 ? v : dflt; }

/** @brief A slope: a FILTER_SLOPES id, any other value the declared default; 1 when it is 24 dB/oct.
 * @param v The host's word, a FILTER_SLOPES id (12 or 24).
 * @return 1 for 24 dB/oct, 0 for 12.
 * @thread audio */
static inline int omx_eq_instance_slope_24(int v) {
  return (v == OMX_FILTER_SLOPES_12 || v == OMX_FILTER_SLOPES_24 ? v : (int)OMX_FILTER_SLOPES_DEFAULT) ==
         OMX_FILTER_SLOPES_24;
}

#define OMX_CONTRACT_STAGE "eq-instance/resolve"
/**
 * @brief Resolve the host's control values into both legs for one cycle. `bypass` non-zero empties the
 * bank. The arguments are the eq kernel's contract controls, in their declared order and units
 * (see the note above). A null instance, one not ready, or a null array is refused and nothing changes.
 * @param s The instance.
 * @param bypass Non-zero makes the EQ a wire; the section histories are kept.
 * @param hpf_on The HPF switch, 0 or 1; anything else the declared default.
 * @param hpf_freq The HPF corner, Hz, clamped into HPF_FREQ_RANGE; non-finite reads the declared default.
 * @param hpf_slope The HPF slope, a FILTER_SLOPES id (12 or 24); anything else the declared default.
 * @param lpf_on The LPF switch, 0 or 1; anything else the declared default.
 * @param lpf_freq The LPF corner, Hz, clamped into LPF_FREQ_RANGE; non-finite reads the declared default.
 * @param lpf_slope The LPF slope, a FILTER_SLOPES id (12 or 24); anything else the declared default.
 * @param band_type Per band, an EQ_BAND_TYPES index; outside them the declared default (bell).
 * @param freq Per band, the centre, Hz, clamped into EQ_FREQ_RANGE; non-finite reads the band's default centre.
 * @param gain Per band, the gain, dB, clamped into EQ_GAIN_RANGE; non-finite reads the declared default.
 * @param q Per band, the Q, clamped by omx_eq_lv2_clamp_q(); non-finite reads the declared default.
 * @param band_on Per band, the switch, 0 or 1; anything else off.
 * @post Both legs are resolved alike: the same switch and the same dirty flag.
 * @thread audio
 */
static inline void omx_eq_instance_resolve(OmxEqInstance *s, int bypass, int hpf_on, float hpf_freq, int hpf_slope,
                                           int lpf_on, float lpf_freq, int lpf_slope,
                                           const int band_type[OMX_EQ_INSTANCE_BANDS],
                                           const float freq[OMX_EQ_INSTANCE_BANDS],
                                           const float gain[OMX_EQ_INSTANCE_BANDS],
                                           const float q[OMX_EQ_INSTANCE_BANDS],
                                           const int band_on[OMX_EQ_INSTANCE_BANDS]) {
  if (!s || !s->ready || !band_type || !freq || !gain || !q || !band_on) return;
  const int hon = omx_eq_instance_switch(hpf_on, (int)OMX_EQ_HPF_ONS_DEFAULT);
  const float hf = omx_clamp_or(hpf_freq, (float)OMX_HPF_FREQ_RANGE_MIN, (float)OMX_HPF_FREQ_RANGE_MAX,
                                OMX_EQ_LV2_HPF_FREQ_DEFAULT);
  const int lon = omx_eq_instance_switch(lpf_on, (int)OMX_EQ_LPF_ONS_DEFAULT);
  const float lf = omx_clamp_or(lpf_freq, (float)OMX_LPF_FREQ_RANGE_MIN, (float)OMX_LPF_FREQ_RANGE_MAX,
                                OMX_EQ_LV2_LPF_FREQ_DEFAULT);
  for (int l = 0; l < 2; l++) {
    struct omx_eq_lv2 *e = &s->leg[l];
    omx_eq_lv2_set_on(e, bypass ? 0 : 1);
    omx_eq_lv2_set_hpf(e, hon, hf, omx_eq_instance_slope_24(hpf_slope));
    omx_eq_lv2_set_lpf(e, lon, lf, omx_eq_instance_slope_24(lpf_slope));
  }
  for (uint32_t i = 0; i < (uint32_t)OMX_EQ_INSTANCE_BANDS; i++) {
    const int type = band_type[i] >= 0 && band_type[i] < OMX_EQ_LV2_TYPE_COUNT ? band_type[i] : (int)OMX_EQ_BAND_TYPES_DEFAULT;
    const float f = freq[i] - freq[i] == 0.0f ? freq[i] : omx_eq_lv2_band_freq_default(i);
    const float g = omx_clamp_or(gain[i], (float)OMX_EQ_GAIN_RANGE_MIN, (float)OMX_EQ_GAIN_RANGE_MAX,
                                 OMX_EQ_LV2_BAND_GAIN_DEFAULT);
    const float bq = q[i] - q[i] == 0.0f ? q[i] : OMX_EQ_LV2_BAND_Q_DEFAULT;
    const int on = omx_eq_instance_switch(band_on[i], 0);
    omx_eq_lv2_set_band(&s->leg[0], i, type, f, g, bq, on);
    omx_eq_lv2_set_band(&s->leg[1], i, type, f, g, bq, on);
  }
  OMX_POST(s->leg[0].on == (bypass ? 0 : 1) && s->leg[0].dirty == s->leg[1].dirty, "both-legs-resolved-alike");
}
#undef OMX_CONTRACT_STAGE

/** @brief One block, stereo: each leg through its core. `in_*` and `out_*` may alias. Not ready is the
 * identity.
 * @param s The instance; null or not ready copies in to out.
 * @param in_l The left input, `n` samples.
 * @param in_r The right input, `n` samples.
 * @param out_l The left output, `n` samples, may be `in_l`.
 * @param out_r The right output, `n` samples, may be `in_r`.
 * @param n The block length, samples; a null port or 0 touches nothing.
 * @thread audio */
static inline void omx_eq_instance_run(OmxEqInstance *s, const float *in_l, const float *in_r, float *out_l,
                                       float *out_r, uint32_t n) {
  if (!omx_instance_block_ok(in_l, in_r, out_l, out_r, n)) return;
  if (!s || !s->ready) {
    omx_instance_copy(in_l, in_r, out_l, out_r, n);
    return;
  }
  omx_eq_lv2_run(&s->leg[0], in_l, out_l, n);
  omx_eq_lv2_run(&s->leg[1], in_r, out_r, n);
}

/** @brief The frames of latency the instance introduces: none (a biquad cascade has no delay line).
 * @param s The instance, unread.
 * @return 0.
 * @thread audio */
static inline uint32_t omx_eq_instance_latency(const OmxEqInstance *s) {
  (void)s;
  return 0u;
}

#endif /* OMX_DSP_FX_EQ_INSTANCE_H */
