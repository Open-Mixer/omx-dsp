// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file balancer_instance.h
 * @brief A spectral balancer: four wide bands, measured against a target tone, walked slowly toward it.
 *
 * The mono sum runs through each band's bandpass (BALANCER_BAND_HZ, BALANCER_Q); its power, averaged
 * over BALANCER_DETECT_MS, is the band's level `D[k]`, dB. The target is the bands' mean with the
 * spectrum's slope about their middle octave, the bands being constant-Q and so BALANCER_BAND_DB_OCT
 * wider each octave: `T[k] = mean(D) + (slope + B)·(log2(f[k]) − mean(log2 f))`. Each band
 * wants `−amount·(D[k] − T[k])`, inside ±rangeDb, and walks there at speedDbPerS on a peaking section
 * per leg. It measures ahead of the sections, so there is no loop, and the settled gains are the closed
 * form. Every 10 ms the gains step and the sections are designed; below BALANCER_GATE_DBFS, or until the
 * detector has settled, they hold.
 *
 * Console use: on MAIN or a group, a slow correction of the tone of the mix against the room's or the
 * programme's long-term shape; on a playback strip, tracks from different sources brought to one tone.
 * A band moves a few dB over seconds, so no note is chased. An amount of 0 and a bypass are the input, bit
 * for bit, and move no state. LATENCY IS ZERO: the sections are minimum phase. Nothing is allocated.
 */
#ifndef OMX_DSP_FX_BALANCER_INSTANCE_H
#define OMX_DSP_FX_BALANCER_INSTANCE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/biquad.h>
#include <omx-dsp/laws.h>
#include <omx-dsp/denormal.h>
#include <omx-dsp/eq_design.h>
#include <omx-dsp/param.h>
#include <omx-dsp/definitions.h>

/** @brief Audio legs in and out: TWO, a stereo pair. */
#define OMX_BALANCER_INSTANCE_CHANNELS 2
/** The bands. */
#define OMX_BALANCER_INSTANCE_BANDS OMX_BALANCER_BAND_HZ_COUNT
/** The ticks a second: every 10 ms. */
#define OMX_BALANCER_INSTANCE_TICKS_PER_S 100u
/** Each band's centre, Hz: BALANCER_BAND_HZ, lowest first; band `k`'s bandpass and peaking section sit there. */
static const float OMX_BALANCER_INSTANCE_HZ[OMX_BALANCER_BAND_HZ_COUNT] = OMX_BALANCER_BAND_HZ_INIT;

/** One instance: each band's detector bandpass and power average, each band's peaking section per leg, the gains
 * the walk has reached and the tick's counters.
 * @invariant `a-tick-ahead`: once ready, 1 to `tick` frames are left before the next tick, so run() always advances. */
typedef struct {
  /** The sample rate init bound the instance to, Hz. */
  float sr;
  float det[OMX_BALANCER_INSTANCE_BANDS][5];    /**< each band's bandpass */
  float det_s[OMX_BALANCER_INSTANCE_BANDS][4];  /**< its history */
  float sum[OMX_BALANCER_INSTANCE_BANDS];       /**< the squares of the running tick */
  float power[OMX_BALANCER_INSTANCE_BANDS];     /**< the averaged power */
  float eq[OMX_BALANCER_INSTANCE_BANDS][5];     /**< each band's peaking section */
  float eq_s[2][OMX_BALANCER_INSTANCE_BANDS][4]; /**< its history, per leg */
  float gain[OMX_BALANCER_INSTANCE_BANDS];      /**< each band's gain now, dB */
  float pole;     /**< the power average's pole per tick */
  float offset[OMX_BALANCER_INSTANCE_BANDS]; /**< each band's octaves from the bands' mean */
  /** @var OmxBalancerInstance::range
   * The most a band's gain moves either way, dB: rangeDb as resolve() clamped it, 1 to 12. */
  /** @var OmxBalancerInstance::step_db
   * The walk per tick, dB: speedDbPerS as resolve() clamped it, over the ticks a second. */
  /** @var OmxBalancerInstance::slope
   * The target spectrum's slope, dB per octave: slopeDbOct as resolve() clamped it, -6 to 0. */
  /** The amount as resolve() last set it, a share 0 to 1: amountPct over 100. */
  float amount, range, step_db, slope;
  /** @var OmxBalancerInstance::left
   * Frames left before the next tick: restart() sets it to `tick`, run() counts it down and refills it. */
  /** @var OmxBalancerInstance::settled
   * Ticks since the last restart(), counted up to `settle`; the gains hold until it gets there. */
  /** @var OmxBalancerInstance::settle
   * The ticks the detector takes to settle, 5 BALANCER_DETECT_MS time constants over the 10 ms tick; set by init. */
  /** Frames per tick: the rate over the ticks a second, set by init. */
  uint32_t tick, left, settled, settle;
  /** Non-zero while bypassed, as the last resolve() set it; run() then leaves the output as the input, bit for bit. */
  int bypass;
  /** Non-zero while the effect has something to do: not bypassed, and an amount above 0; while zero, run() moves no state. */
  int enabled;
  /** Non-zero once init bound the instance to a usable rate; while zero, resolve() does nothing and run() leaves the output as the input. */
  int ready;
} OmxBalancerInstance;

static inline void omx_balancer_instance_resolve(OmxBalancerInstance *s, int bypass, float amount_pct, float range_db,
                                                 float speed_db_per_s, float slope_db_oct);

/** Each section flat and the detector empty: the engage edge.
 * @param s The instance, ready.
 * @thread audio */
static inline void omx_balancer_instance_restart(OmxBalancerInstance *s) {
  memset(s->det_s, 0, sizeof s->det_s);
  memset(s->sum, 0, sizeof s->sum);
  memset(s->power, 0, sizeof s->power);
  memset(s->eq_s, 0, sizeof s->eq_s);
  for (uint32_t k = 0; k < OMX_BALANCER_INSTANCE_BANDS; k++) {
    s->gain[k] = 0.0f;
    omx_eq_design_f(OMX_EQ_PEAKING, (double)OMX_BALANCER_INSTANCE_HZ[k], OMX_BALANCER_Q_DOUBLE, 0.0, (double)s->sr, s->eq[k]);
  }
  s->left = s->tick;
  s->settled = 0u;
}

/** Bind an instance to its rate. Returns 1 when usable, 0 when not: the rate must be one of the oracle
 * set. It comes up at its declared defaults, an amount of 0. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, one of the oracle set.
 * @return 1 when usable, 0 when not: a rate the console does not declare (the oracle set, 32 to 192 kHz) is refused, `ready` stays clear and run() is the identity.
 * @thread control */
static inline int omx_balancer_instance_init(OmxBalancerInstance *s, float sr) {
  if (!omx_instance_bind(s, sizeof(*s), sr)) return 0;
  s->sr = sr;
  s->ready = 1;
  s->tick = (uint32_t)sr / OMX_BALANCER_INSTANCE_TICKS_PER_S;
  const double tick_ms = 1000.0 / (double)OMX_BALANCER_INSTANCE_TICKS_PER_S;
  s->pole = (float)exp(-tick_ms / OMX_BALANCER_DETECT_MS);
  /* the detector has settled to 0.1 dB after 5 time constants */
  s->settle = (uint32_t)(5.0 * OMX_BALANCER_DETECT_MS / tick_ms);
  double mean = 0.0;
  for (uint32_t k = 0; k < OMX_BALANCER_INSTANCE_BANDS; k++) mean += log2((double)OMX_BALANCER_INSTANCE_HZ[k]);
  mean /= (double)OMX_BALANCER_INSTANCE_BANDS;
  for (uint32_t k = 0; k < OMX_BALANCER_INSTANCE_BANDS; k++) {
    s->offset[k] = (float)(log2((double)OMX_BALANCER_INSTANCE_HZ[k]) - mean);
    omx_eq_design_f(OMX_EQ_BANDPASS, (double)OMX_BALANCER_INSTANCE_HZ[k], OMX_BALANCER_Q_DOUBLE, 0.0, (double)sr, s->det[k]);
  }
  omx_balancer_instance_restart(s);
  omx_balancer_instance_resolve(s, 0, (float)OMX_BALANCER_AMOUNT_PCT_RANGE_DEFAULT, (float)OMX_BALANCER_RANGE_DB_RANGE_DEFAULT,
                                (float)OMX_BALANCER_SPEED_DB_PER_S_RANGE_DEFAULT, (float)OMX_BALANCER_SLOPE_DB_OCT_RANGE_DEFAULT);
  return 1;
}

#define OMX_CONTRACT_STAGE "balancer/instance-resolve"
/**
 * Resolve the host's control values for one cycle. `bypass` non-zero makes run() the identity. The
 * arguments are the kernel's contract controls in their declared order, each clamped into its travel, a
 * non-finite one reading as its default. A face that comes back into use starts over.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity.
 * @param amount_pct amountPct, 0 to 100 \%, default 0: How much of each band's distance from the target tone the face
 *        takes out, percent.
 * @param range_db rangeDb, 1 to 12 dB, default 3: The most any one band moves, dB, either way.
 * @param speed_db_per_s speedDbPerS, 0.1 to 6 dB, default 0.5: How fast each band walks, dB per second: slow enough
 *        that a mix's tone drifts into place and no note is chased.
 * @param slope_db_oct slopeDbOct, -6 to 0 dB/oct, default -3: The target spectrum's slope, dB per octave of density.
 * @pre none (a null or not-ready instance is left as it is, and every control is clamped into its travel).
 * @post `controls-inside-the-travels`: the amount inside [0, 1], the range and the per-tick step above 0.
 * @thread audio
 */
static inline void omx_balancer_instance_resolve(OmxBalancerInstance *s, int bypass, float amount_pct, float range_db,
                                                 float speed_db_per_s, float slope_db_oct) {
  if (!s || !s->ready) return;
  const float am = omx_clamp_or(amount_pct, (float)OMX_BALANCER_AMOUNT_PCT_RANGE_MIN, (float)OMX_BALANCER_AMOUNT_PCT_RANGE_MAX,
                                (float)OMX_BALANCER_AMOUNT_PCT_RANGE_DEFAULT);
  const float rg = omx_clamp_or(range_db, (float)OMX_BALANCER_RANGE_DB_RANGE_MIN, (float)OMX_BALANCER_RANGE_DB_RANGE_MAX,
                                (float)OMX_BALANCER_RANGE_DB_RANGE_DEFAULT);
  const float sp = omx_clamp_or(speed_db_per_s, (float)OMX_BALANCER_SPEED_DB_PER_S_RANGE_MIN,
                                (float)OMX_BALANCER_SPEED_DB_PER_S_RANGE_MAX, (float)OMX_BALANCER_SPEED_DB_PER_S_RANGE_DEFAULT);
  const float sl = omx_clamp_or(slope_db_oct, (float)OMX_BALANCER_SLOPE_DB_OCT_RANGE_MIN, (float)OMX_BALANCER_SLOPE_DB_OCT_RANGE_MAX,
                                (float)OMX_BALANCER_SLOPE_DB_OCT_RANGE_DEFAULT);
  const int was = s->enabled;
  s->amount = am * 0.01f;
  s->range = rg;
  s->step_db = sp / (float)OMX_BALANCER_INSTANCE_TICKS_PER_S;
  s->slope = sl;
  s->bypass = bypass ? 1 : 0;
  s->enabled = !s->bypass && am > 0.0f;
  if (s->enabled && !was) omx_balancer_instance_restart(s);
  OMX_POST(s->amount >= 0.0f && s->amount <= 1.0f && s->range > 0.0f && s->step_db > 0.0f, "controls-inside-the-travels");
}
#undef OMX_CONTRACT_STAGE

/** One tick's decision: average the power, read the target, step each gain, design what moved. RT-safe: the
 * designer's exp, cos, sin and sqrt, each, classified maths.
 * @param s The instance, ready; its `sum` holds the tick's squares and is cleared.
 * @thread audio */
static inline void omx_balancer_tick(OmxBalancerInstance *s) {
  float db[OMX_BALANCER_INSTANCE_BANDS], mean = 0.0f;
  for (uint32_t k = 0; k < OMX_BALANCER_INSTANCE_BANDS; k++) {
    const float p = s->sum[k] / (float)s->tick;
    s->sum[k] = 0.0f;
    s->power[k] = omx_flush(p + s->pole * (s->power[k] - p));
    db[k] = 10.0f * log10f(s->power[k] > 1e-20f ? s->power[k] : 1e-20f);
    mean += db[k];
  }
  mean /= (float)OMX_BALANCER_INSTANCE_BANDS;
  if (s->settled < s->settle) s->settled++;
  if (s->settled < s->settle || mean <= (float)OMX_BALANCER_GATE_DBFS) return;
  for (uint32_t k = 0; k < OMX_BALANCER_INSTANCE_BANDS; k++) {
    float want = -s->amount * (db[k] - (mean + (s->slope + (float)OMX_BALANCER_BAND_DB_OCT) * s->offset[k]));
    want = want > s->range ? s->range : want < -s->range ? -s->range : want;
    const float d = want - s->gain[k];
    const float next = d > s->step_db ? s->gain[k] + s->step_db : d < -s->step_db ? s->gain[k] - s->step_db : want;
    if (next != s->gain[k]) {
      s->gain[k] = next;
      omx_eq_design_f(OMX_EQ_PEAKING, (double)OMX_BALANCER_INSTANCE_HZ[k], OMX_BALANCER_Q_DOUBLE, (double)next, (double)s->sr, s->eq[k]);
    }
  }
}

#define OMX_CONTRACT_STAGE "balancer/instance-run"
/**
 * THE AUDIO CALLBACK'S WHOLE SHARE: the detector over the mono sum, the sections over both legs, in to
 * out. `in_*` and `out_*` may alias. Not ready, bypassed or an amount of 0 is the identity and moves no state.
 * @param s The instance; null, not ready or bypassed leaves `out_*` holding `in_*`.
 * @param in_l The left input, `n` frames.
 * @param in_r The right input, `n` frames.
 * @param out_l The left output, `n` frames, may be `in_l`.
 * @param out_r The right output, `n` frames, may be `in_r`.
 * @param n The block length, frames; a null port or 0 touches nothing.
 * @pre none (any float word may come in: while the face is not bypassed, one that no sound can be counts as 0).
 * @post `finite-out`: while the face is not bypassed, both output legs are finite.
 * @invariant `a-tick-ahead`.
 * @thread audio
 */
static inline void omx_balancer_instance_run(OmxBalancerInstance *s, const float *in_l, const float *in_r, float *out_l,
                                             float *out_r, uint32_t n) {
  uint32_t o = 0u;
  if (!omx_instance_through_engaged(in_l, in_r, out_l, out_r, n, s && s->ready && !s->bypass)) return;
  if (!s->enabled) return;
  while (o < n) {
    const uint32_t m = s->left < n - o ? s->left : n - o;
    for (uint32_t i = o; i < o + m; i++) {
      float l = out_l[i], r = out_r[i];
      const float mono = 0.5f * (l + r);
      for (uint32_t k = 0; k < OMX_BALANCER_INSTANCE_BANDS; k++) {
        const float b = omx_biquad(mono, s->det[k], s->det_s[k]);
        s->sum[k] += b * b;
        l = omx_biquad(l, s->eq[k], s->eq_s[0][k]);
        r = omx_biquad(r, s->eq[k], s->eq_s[1][k]);
      }
      out_l[i] = l;
      out_r[i] = r;
    }
    s->left -= m;
    o += m;
    if (s->left == 0u) {
      omx_balancer_tick(s);
      s->left = s->tick;
    }
  }
  OMX_INVARIANT(s->left >= 1u && s->left <= s->tick, "a-tick-ahead");
  OMX_POST(omx_block_pair_finite(out_l, out_r, n), "finite-out");
}
#undef OMX_CONTRACT_STAGE

/** The band<n>GainDb readouts: band `k`'s gain now, dB, `k` from 0.
 * @param s The instance; null reads 0.
 * @param k The band, 0 to OMX_BALANCER_INSTANCE_BANDS - 1; any other reads 0.
 * @return The band's gain, dB, inside the range travel either way; 0 for a null instance or a band out of range.
 * @thread audio */
static inline float omx_balancer_instance_band_gain_db(const OmxBalancerInstance *s, uint32_t k) {
  return s && k < OMX_BALANCER_INSTANCE_BANDS ? s->gain[k] : 0.0f;
}

/** The frames of latency the instance introduces: none.
 * @param s The instance.
 * @return 0.
 * @thread audio */
static inline uint32_t omx_balancer_instance_latency(const OmxBalancerInstance *s) {
  (void)s;
  return 0u;
}

#endif /* OMX_DSP_FX_BALANCER_INSTANCE_H */
