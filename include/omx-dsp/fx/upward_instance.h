// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file upward_instance.h
 * @brief An upward compressor as a plugin instance: what is quiet comes up, what is loud is left alone.
 *
 * It mints no DSP: one slot of the dynamics kernel (omx_dynamics) on omx_dyn's UPWARD law, an RMS
 * detector, stereo-linked, UPWARD_KNEE_DB of knee: the lift is `(1 − 1/R)(T − L)` under the threshold,
 * capped at the range. A ratio of 1 or a range of 0 is the input, bit for bit, and moves no state. A slot
 * that comes back into use starts from silence.
 *
 * Console use: a talk or a podcast strip, a lavalier that sits low, a quiet speaker on a conference
 * bus: the detail rises and the peaks stay where they are. LATENCY IS ZERO. Nothing is allocated; every
 * word of state is in {@link OmxUpwardInstance}.
 */
#ifndef OMX_DSP_FX_UPWARD_INSTANCE_H
#define OMX_DSP_FX_UPWARD_INSTANCE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/dyn.h>
#include <omx-dsp/onepole.h>
#include <omx-dsp/param.h>
#include <omx-dsp/units.h>
#include <omx-dsp/definitions.h>

/** @brief Audio legs in and out: TWO, a stereo pair. */
#define OMX_UPWARD_INSTANCE_CHANNELS 2

/** @brief One instance: one dynamics slot in upward mode, its state and the gainDb readout.
 * @invariant `bypassed-is-not-enabled`: `enabled` is clear while `bypass` is set. */
typedef struct {
  /** The sample rate init bound the instance to, Hz. */
  float sr;
  /** The dynamics slot's controls as resolve() last built them (upward mode, RMS detect); run() hands them to
   * omx_dynamics(). */
  struct omx_dyn atom;
  /** The slot's running state, carried from block to block and handed to omx_dynamics() with the atom; init and the
   * engage edge clear it. */
  struct omx_dyn_state st;
  float gain_db; /**< the gainDb readout */
  /** Non-zero while bypassed, as the last resolve() set it; run() then leaves the output as the input, bit for bit. */
  int bypass;
  /** Non-zero while the effect has something to do: not bypassed, and a ratio above 1 with a range above 0; while zero, run() moves no state. */
  int enabled;
  /** Non-zero once init bound the instance to a usable rate; while zero, resolve() does nothing and run() leaves the output as the input. */
  int ready;
} OmxUpwardInstance;

static inline void omx_upward_instance_resolve(OmxUpwardInstance *s, int bypass, float threshold_db, float ratio,
                                               float range_db, float attack_ms, float release_ms);

/** Bind an instance to its rate. Returns 1 when usable, 0 when not: the rate must be one of the oracle
 * set. It comes up at its declared defaults, a ratio of 1. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, one of the oracle set.
 * @return 1 when usable, 0 when not: a rate the console does not declare (the oracle set, 32 to 192 kHz) is refused, `ready` stays clear and run() is the identity.
 * @thread control */
static inline int omx_upward_instance_init(OmxUpwardInstance *s, float sr) {
  if (!omx_instance_bind(s, sizeof(*s), sr)) return 0;
  s->sr = sr;
  s->ready = 1;
  omx_dyn_state_init(&s->st, 1u);
  omx_upward_instance_resolve(s, 0, (float)OMX_UPWARD_THRESHOLD_DB_RANGE_DEFAULT, (float)OMX_UPWARD_RATIO_RANGE_DEFAULT,
                              (float)OMX_UPWARD_RANGE_DB_RANGE_DEFAULT, (float)OMX_UPWARD_ATTACK_MS_RANGE_DEFAULT,
                              (float)OMX_UPWARD_RELEASE_MS_RANGE_DEFAULT);
  return 1;
}

#define OMX_CONTRACT_STAGE "upward/instance-resolve"
/**
 * Resolve the host's control values for one cycle. `bypass` non-zero makes run() the identity. The
 * arguments are the upward kernel's contract controls in their declared order, each clamped into its
 * travel, a non-finite one reading as its default.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity.
 * @param threshold_db thresholdDb, -70 to 0 dB, default -40: The level, dBFS, under which the face starts to lift.
 * @param ratio ratio, 1 to 10, default 1: The upward ratio: the lift is (1 - 1/ratio) of the distance under the
 *        threshold.
 * @param range_db rangeDb, 0 to 24 dB, default 6: The largest lift, dB: a signal far under the threshold, the room's
 *        noise included, rises by this and no more.
 * @param attack_ms attackMs, 0.1 to 100 ms, default 5: How fast the detector follows a rise, ms; a rise takes the lift
 *        away.
 * @param release_ms releaseMs, 5 to 3000 ms, default 200: How fast the detector follows a fall, ms; a fall brings the
 *        lift in.
 * @pre none (a null or not-ready instance is left as it is, and every control is clamped into its travel).
 * @post `atom-inside-the-law`: the ratio at least 1 and the range not negative.
 * @invariant `bypassed-is-not-enabled`.
 * @thread audio
 */
static inline void omx_upward_instance_resolve(OmxUpwardInstance *s, int bypass, float threshold_db, float ratio,
                                               float range_db, float attack_ms, float release_ms) {
  if (!s || !s->ready) return;
  const float th = omx_clamp_or(threshold_db, (float)OMX_UPWARD_THRESHOLD_DB_RANGE_MIN,
                                (float)OMX_UPWARD_THRESHOLD_DB_RANGE_MAX, (float)OMX_UPWARD_THRESHOLD_DB_RANGE_DEFAULT);
  const float ra = omx_clamp_or(ratio, (float)OMX_UPWARD_RATIO_RANGE_MIN, (float)OMX_UPWARD_RATIO_RANGE_MAX,
                                (float)OMX_UPWARD_RATIO_RANGE_DEFAULT);
  const float rg = omx_clamp_or(range_db, (float)OMX_UPWARD_RANGE_DB_RANGE_MIN, (float)OMX_UPWARD_RANGE_DB_RANGE_MAX,
                                (float)OMX_UPWARD_RANGE_DB_RANGE_DEFAULT);
  const float at = omx_clamp_or(attack_ms, (float)OMX_UPWARD_ATTACK_MS_RANGE_MIN, (float)OMX_UPWARD_ATTACK_MS_RANGE_MAX,
                                (float)OMX_UPWARD_ATTACK_MS_RANGE_DEFAULT);
  const float rl = omx_clamp_or(release_ms, (float)OMX_UPWARD_RELEASE_MS_RANGE_MIN, (float)OMX_UPWARD_RELEASE_MS_RANGE_MAX,
                                (float)OMX_UPWARD_RELEASE_MS_RANGE_DEFAULT);
  const int was = s->enabled;
  struct omx_dyn *d = &s->atom;
  memset(d, 0, sizeof(*d));
  d->enabled = 1;
  d->gc.mode = OMX_DYN_UPWARD;
  d->gc.thresh_db = th;
  d->gc.ratio = ra;
  d->gc.knee_db = (float)OMX_UPWARD_KNEE_DB;
  d->gc.range_db = rg;
  d->gc.makeup_lin = 1.0f;
  d->detect = OMX_DETECT_RMS;
  d->ovs_mode = OMX_DYN_OVS_OFF;
  d->attack_ms = at;
  d->attack_coeff = omx_pole_from_time_ms(at, s->sr);
  d->release_coeff = omx_pole_from_time_ms(rl, s->sr);
  s->bypass = bypass ? 1 : 0;
  s->enabled = !s->bypass && ra > 1.0f && rg > 0.0f;
  if (s->enabled && !was) omx_dyn_state_init(&s->st, 1u);
  OMX_INVARIANT(!(s->bypass && s->enabled), "bypassed-is-not-enabled");
  OMX_POST(d->gc.ratio >= 1.0f && d->gc.range_db >= 0.0f, "atom-inside-the-law");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "upward/instance-run"
/**
 * THE AUDIO CALLBACK'S WHOLE SHARE: the slot over both legs, in to out. `in_*` and `out_*` may alias.
 * Not ready, bypassed, a ratio of 1 or a range of 0 is the identity and moves no state.
 * @param s The instance; null, not ready or bypassed leaves `out_*` holding `in_*`.
 * @param in_l The left input, `n` frames.
 * @param in_r The right input, `n` frames.
 * @param out_l The left output, `n` frames, may be `in_l`.
 * @param out_r The right output, `n` frames, may be `in_r`.
 * @param n The block length, frames; a null port or 0 touches nothing.
 * @pre none (any float word may come in: while the face is not bypassed, one that no sound can be counts as 0).
 * @post `finite-out`: while the face is not bypassed, both output legs are finite.
 * @thread audio
 */
static inline void omx_upward_instance_run(OmxUpwardInstance *s, const float *in_l, const float *in_r, float *out_l,
                                           float *out_r, uint32_t n) {
  if (!omx_instance_copy_through(in_l, in_r, out_l, out_r, n)) return;
  if (!s || !s->ready) return;
  s->gain_db = 0.0f;
  if (s->bypass) return;
  omx_instance_clean(out_l, out_r, n);
  if (!s->enabled) return;
  float before = 0.0f, after = 0.0f;
  for (uint32_t i = 0; i < n; i++) {
    const float m = fmaxf(fabsf(out_l[i]), fabsf(out_r[i]));
    before = m > before ? m : before;
  }
  omx_dynamics(out_l, out_r, n, &s->atom, &s->st);
  for (uint32_t i = 0; i < n; i++) {
    const float m = fmaxf(fabsf(out_l[i]), fabsf(out_r[i]));
    after = m > after ? m : after;
  }
  s->gain_db = before > 0.0f && after > before ? omx_lin_to_db(after / before) : 0.0f;
  OMX_POST(omx_block_pair_finite(out_l, out_r, n), "finite-out");
}
#undef OMX_CONTRACT_STAGE

/** The gainDb readout: what the last block's loudest sample rose by, dB.
 * @param s The instance; null reads 0.
 * @return The rise of the block's loudest sample, dB, 0 or positive; 0 when disengaged or not ready.
 * @thread audio */
static inline float omx_upward_instance_gain_db(const OmxUpwardInstance *s) { return s ? s->gain_db : 0.0f; }

/** The frames of latency the instance introduces: none.
 * @param s The instance.
 * @return 0.
 * @thread audio */
static inline uint32_t omx_upward_instance_latency(const OmxUpwardInstance *s) {
  (void)s;
  return 0u;
}

#endif /* OMX_DSP_FX_UPWARD_INSTANCE_H */
