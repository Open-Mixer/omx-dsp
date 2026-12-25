/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
 *
 * leveler_instance.h — one-knob dynamics as a plugin instance: an amount, a direction and a speed
 * for a second engineer, a volunteer desk or a speech channel. It mints no DSP: it is two slots of the
 * dynamics kernel (omx_dynamics), a downward compressor and an upward one (omx_dyn's UPWARD law), both
 * on an RMS detector with LEVELER_KNEE_DB of knee, stereo-linked.
 *
 *   1. RESOLVE. omx_leveler_instance_resolve() takes the leveler kernel's contract controls in
 *      their declared order (data/kernels/leveler.json). The amount reads the declared table: at each
 *      point of LEVELER_AMOUNT_POINTS a row of the downward slot's threshold, ratio and make-up
 *      (LEVELER_DOWN_*) and of the upward slot's threshold, ratio and largest boost (LEVELER_UP_*),
 *      linear between two points (omx_leveler_table()). The speed picks an attack and a release
 *      from LEVELER_SPEED_ATTACK_MS and LEVELER_SPEED_RELEASE_MS. The direction runs the downward
 *      slot, the upward one, or both in series, downward first.
 *   2. RUN. Each engaged slot over both legs in place. An amount of 0 is the input, bit for bit, and
 *      moves no state. A slot that comes back into use (after an amount of 0, a bypass, or a direction
 *      that did not run it) starts from silence, the engage edge of the transient face.
 *
 * LATENCY IS ZERO: the slots never take the 4x control path. Nothing is allocated; every word of state
 * is in {@link OmxLevelerInstance}.
 */
/**
 * @file leveler_instance.h
 * @brief one-knob dynamics as a plugin instance: an amount, a direction and a speed for a second engineer, a volunteer desk or a speech channel. It mints no DSP: it is two slots of the dynamics kernel (omx_dynamics), a downward compressor and an upward one (omx_dyn's UPWARD law), both on an RMS detector with LEVELER_KNEE_DB of knee, stereo-linked.
 */
#ifndef OMX_DSP_FX_LEVELER_INSTANCE_H
#define OMX_DSP_FX_LEVELER_INSTANCE_H

#include <stdint.h>
#include <string.h>

#include <omx-dsp/dyn.h>
#include <omx-dsp/onepole.h>
#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/param.h>
#include <omx-dsp/units.h>
#include <omx-dsp/definitions.h>

/** @brief Audio legs in and out: TWO, a stereo pair. */
#define OMX_LEVELER_INSTANCE_CHANNELS 2

/** The table's amount points, percent: LEVELER_AMOUNT_POINTS, rising; each row below has one entry per point. */
static const float OMX_LEVELER_INSTANCE_POINTS[OMX_LEVELER_AMOUNT_POINTS_COUNT] = OMX_LEVELER_AMOUNT_POINTS_INIT;
/** The downward slot's threshold at each amount point, dB: LEVELER_DOWN_THRESHOLD_DB. */
static const float OMX_LEVELER_INSTANCE_DOWN_T[OMX_LEVELER_DOWN_THRESHOLD_DB_COUNT] = OMX_LEVELER_DOWN_THRESHOLD_DB_INIT;
/** The downward slot's ratio at each amount point: LEVELER_DOWN_RATIO. */
static const float OMX_LEVELER_INSTANCE_DOWN_R[OMX_LEVELER_DOWN_RATIO_COUNT] = OMX_LEVELER_DOWN_RATIO_INIT;
/** The downward slot's make-up at each amount point, dB: LEVELER_DOWN_MAKEUP_DB. */
static const float OMX_LEVELER_INSTANCE_DOWN_M[OMX_LEVELER_DOWN_MAKEUP_DB_COUNT] = OMX_LEVELER_DOWN_MAKEUP_DB_INIT;
/** The upward slot's threshold at each amount point, dB: LEVELER_UP_THRESHOLD_DB. */
static const float OMX_LEVELER_INSTANCE_UP_T[OMX_LEVELER_UP_THRESHOLD_DB_COUNT] = OMX_LEVELER_UP_THRESHOLD_DB_INIT;
/** The upward slot's ratio at each amount point: LEVELER_UP_RATIO. */
static const float OMX_LEVELER_INSTANCE_UP_R[OMX_LEVELER_UP_RATIO_COUNT] = OMX_LEVELER_UP_RATIO_INIT;
/** The upward slot's largest boost at each amount point, dB: LEVELER_UP_RANGE_DB. */
static const float OMX_LEVELER_INSTANCE_UP_RANGE[OMX_LEVELER_UP_RANGE_DB_COUNT] = OMX_LEVELER_UP_RANGE_DB_INIT;
/** Each speed's attack, ms, slow first: LEVELER_SPEED_ATTACK_MS. */
static const float OMX_LEVELER_INSTANCE_ATTACK[OMX_LEVELER_SPEED_ATTACK_MS_COUNT] = OMX_LEVELER_SPEED_ATTACK_MS_INIT;
/** Each speed's release, ms, slow first: LEVELER_SPEED_RELEASE_MS. */
static const float OMX_LEVELER_INSTANCE_RELEASE[OMX_LEVELER_SPEED_RELEASE_MS_COUNT] = OMX_LEVELER_SPEED_RELEASE_MS_INIT;
/** Both slots' knee, dB: LEVELER_KNEE_DB. */
#define OMX_LEVELER_INSTANCE_KNEE ((float)OMX_LEVELER_KNEE_DB)
_Static_assert(OMX_LEVELER_DOWN_THRESHOLD_DB_COUNT == OMX_LEVELER_AMOUNT_POINTS_COUNT &&
                   OMX_LEVELER_DOWN_RATIO_COUNT == OMX_LEVELER_AMOUNT_POINTS_COUNT &&
                   OMX_LEVELER_DOWN_MAKEUP_DB_COUNT == OMX_LEVELER_AMOUNT_POINTS_COUNT &&
                   OMX_LEVELER_UP_THRESHOLD_DB_COUNT == OMX_LEVELER_AMOUNT_POINTS_COUNT &&
                   OMX_LEVELER_UP_RATIO_COUNT == OMX_LEVELER_AMOUNT_POINTS_COUNT &&
                   OMX_LEVELER_UP_RANGE_DB_COUNT == OMX_LEVELER_AMOUNT_POINTS_COUNT,
               "one row entry per amount point");
_Static_assert(OMX_LEVELER_SPEED_ATTACK_MS_COUNT == OMX_LEVELER_SPEEDS_COUNT &&
                   OMX_LEVELER_SPEED_RELEASE_MS_COUNT == OMX_LEVELER_SPEEDS_COUNT,
               "one attack and one release per speed");

/** One row of the table read at an amount. */
struct omx_leveler_row {
  /** @var omx_leveler_row::down_r
   * The downward slot's ratio. */
  /** @var omx_leveler_row::down_m
   * The downward slot's make-up, dB. */
  /** The downward slot's threshold, dB. */
  float down_t, down_r, down_m;
  /** @var omx_leveler_row::up_r
   * The upward slot's ratio. */
  /** @var omx_leveler_row::up_range
   * The upward slot's largest boost, dB. */
  /** The upward slot's threshold, dB. */
  float up_t, up_r, up_range;
};

/**
 * The table read at `amount` (percent, inside LEVELER_AMOUNT_POINTS' span): each column linear between
 * the two points around it, exactly the row at a point. RT-safe: arithmetic. Pure.
 * @param amount The amount, percent, inside LEVELER_AMOUNT_POINTS' span.
 * @return The row at `amount`.
 * @thread audio
 */
static inline struct omx_leveler_row omx_leveler_table(float amount) {
  uint32_t k = 0u;
  while (k + 2u < OMX_LEVELER_AMOUNT_POINTS_COUNT && amount > OMX_LEVELER_INSTANCE_POINTS[k + 1u]) k++;
  const float u = (amount - OMX_LEVELER_INSTANCE_POINTS[k]) / (OMX_LEVELER_INSTANCE_POINTS[k + 1u] - OMX_LEVELER_INSTANCE_POINTS[k]);
#define OMX_LEVELER_LERP(t) ((t)[k] + u * ((t)[k + 1u] - (t)[k]))
  const struct omx_leveler_row r = {OMX_LEVELER_LERP(OMX_LEVELER_INSTANCE_DOWN_T), OMX_LEVELER_LERP(OMX_LEVELER_INSTANCE_DOWN_R),
                                    OMX_LEVELER_LERP(OMX_LEVELER_INSTANCE_DOWN_M), OMX_LEVELER_LERP(OMX_LEVELER_INSTANCE_UP_T),
                                    OMX_LEVELER_LERP(OMX_LEVELER_INSTANCE_UP_R), OMX_LEVELER_LERP(OMX_LEVELER_INSTANCE_UP_RANGE)};
#undef OMX_LEVELER_LERP
  return r;
}
/** @def OMX_LEVELER_LERP(t)
 * Column `t` of the table read between points `k` and `k + 1` at the share `u`: defined and undefined inside
 * omx_leveler_table(), which alone uses it. */

/** One instance: the downward and the upward slot, each an atom and its state, and the controls as resolved.
 * @invariant `bypassed-is-not-enabled`: `enabled` is clear while `bypass` is set. */
typedef struct {
  /** The sample rate init bound the instance to, Hz. */
  float sr;
  struct omx_dyn down, up;           /**< the two slots' atoms */
  /** @var OmxLevelerInstance::up_st
   * The upward slot's state; init and the slot's engage edge clear it, run() carries it. */
  /** The downward slot's state; init and the slot's engage edge clear it, run() carries it. */
  struct omx_dyn_state down_st, up_st;
  float amt; /**< the amount as resolved, percent */
  int dir;   /**< the direction as resolved, an OMX_LEVELER_DIRECTIONS_* member */
  int spd;   /**< the speed as resolved, an OMX_LEVELER_SPEEDS_* member */
  /** Non-zero while bypassed, as the last resolve() set it; run() then leaves the output as the input, bit for bit. */
  int bypass;
  /** Non-zero while the effect has something to do: not bypassed, and an amount above 0; while zero, run() moves no state. */
  int enabled;
  /** Non-zero once init bound the instance to a usable rate; while zero, resolve() does nothing and run() leaves the output as the input. */
  int ready;
} OmxLevelerInstance;

static inline void omx_leveler_instance_resolve(OmxLevelerInstance *s, int bypass, float amount, int direction, int speed);

/** Bind an instance to its rate. Returns 1 when usable, 0 when not: the rate must be one of the oracle
 * set. The leveler comes up at its declared defaults, an amount of 0. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, one of the oracle set.
 * @return 1 when usable, 0 when not: a rate the console does not declare (the oracle set, 32 to 192 kHz) is refused, `ready` stays clear and run() is the identity.
 * @thread control */
static inline int omx_leveler_instance_init(OmxLevelerInstance *s, float sr) {
  if (!omx_instance_bind(s, sizeof(*s), sr)) return 0;
  s->sr = sr;
  s->ready = 1;
  omx_dyn_state_init(&s->down_st, 1u);
  omx_dyn_state_init(&s->up_st, 1u);
  omx_leveler_instance_resolve(s, 0, (float)OMX_LEVELER_AMOUNT_RANGE_DEFAULT, (int)OMX_LEVELER_DIRECTIONS_DEFAULT,
                               (int)OMX_LEVELER_SPEEDS_DEFAULT);
  return 1;
}

/** One slot's atom: `mode`, the row's threshold, ratio, boost and make-up, the speed's poles.
 * @param d The slot's atom; every word of it is written, `enabled` set to 1.
 * @param mode The gain computer's mode: OMX_DYN_ABOVE for the downward slot, OMX_DYN_UPWARD for the upward one.
 * @param t The threshold, dB.
 * @param r The ratio.
 * @param range The gain computer's range, dB: the upward slot's largest boost; 0 for the downward slot.
 * @param makeup_db The make-up, dB.
 * @param att_ms The attack, ms.
 * @param rel_ms The release, ms.
 * @param sr The sample rate, Hz.
 * @thread audio */
static inline void omx_leveler_slot(struct omx_dyn *d, int mode, float t, float r, float range, float makeup_db,
                                    float att_ms, float rel_ms, float sr) {
  memset(d, 0, sizeof(*d));
  d->enabled = 1;
  d->gc.mode = mode;
  d->gc.thresh_db = t;
  d->gc.ratio = r;
  d->gc.knee_db = OMX_LEVELER_INSTANCE_KNEE;
  d->gc.range_db = range;
  d->gc.makeup_lin = omx_db_to_lin(makeup_db);
  d->detect = OMX_DETECT_RMS;
  d->ovs_mode = OMX_DYN_OVS_OFF;
  d->attack_ms = att_ms;
  d->attack_coeff = omx_pole_from_time_ms(att_ms, sr);
  d->release_coeff = omx_pole_from_time_ms(rel_ms, sr);
}

#define OMX_CONTRACT_STAGE "leveler/instance-resolve"
/**
 * Resolve the host's control values for one cycle. `bypass` non-zero makes run() the identity. The
 * arguments are the leveler kernel's contract controls in their declared order: the amount (percent),
 * the direction (a LEVELER_DIRECTIONS index) and the speed (a LEVELER_SPEEDS index); an index outside
 * its set reads as its default.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity.
 * @param amount amount, 0 to 100 \%, default 0: How hard the leveler works, percent: the one knob.
 * @param direction direction, the place in down, up, both (0 to 2), default both: Which way the leveler works, in the
 *        order of the integer the kernel reads: down, a compressor over the loud passages; up, an upward compressor
 *        under the quiet ones (omx_dyn's UPWARD law); both, the two in series, down first.
 * @param speed speed, the place in slow, medium, fast (0 to 2), default medium: How fast the leveler follows, in the
 *        order of the integer the kernel reads: slow, medium, fast; each an attack and a release from
 *        LEVELER_SPEED_ATTACK_MS and LEVELER_SPEED_RELEASE_MS.
 * @pre none (a null or not-ready instance is left as it is, and every control is clamped into its travel).
 * @post `row-inside-the-laws`: both ratios at least 1 and the upward range not negative.
 * @invariant `bypassed-is-not-enabled`.
 * @thread audio
 */
static inline void omx_leveler_instance_resolve(OmxLevelerInstance *s, int bypass, float amount, int direction, int speed) {
  if (!s || !s->ready) return;
  s->amt = omx_clamp_or(amount, (float)OMX_LEVELER_AMOUNT_RANGE_MIN, (float)OMX_LEVELER_AMOUNT_RANGE_MAX,
                        (float)OMX_LEVELER_AMOUNT_RANGE_DEFAULT);
  s->dir = direction >= 0 && direction < (int)OMX_LEVELER_DIRECTIONS_COUNT ? direction : (int)OMX_LEVELER_DIRECTIONS_DEFAULT;
  s->spd = speed >= 0 && speed < (int)OMX_LEVELER_SPEEDS_COUNT ? speed : (int)OMX_LEVELER_SPEEDS_DEFAULT;
  const struct omx_leveler_row row = omx_leveler_table(s->amt);
  const float att = OMX_LEVELER_INSTANCE_ATTACK[s->spd], rel = OMX_LEVELER_INSTANCE_RELEASE[s->spd];
  const int down_was = s->enabled && s->down.enabled, up_was = s->enabled && s->up.enabled;
  omx_leveler_slot(&s->down, OMX_DYN_ABOVE, row.down_t, row.down_r, 0.0f, row.down_m, att, rel, s->sr);
  omx_leveler_slot(&s->up, OMX_DYN_UPWARD, row.up_t, row.up_r, row.up_range, 0.0f, att, rel, s->sr);
  s->down.enabled = s->dir != OMX_LEVELER_DIRECTIONS_UP;
  s->up.enabled = s->dir != OMX_LEVELER_DIRECTIONS_DOWN;
  s->bypass = bypass ? 1 : 0;
  s->enabled = !s->bypass && s->amt > 0.0f;
  /* The engage edge, per slot: a slot that comes back into use starts from silence, never from the
   * envelope it held when it stopped. */
  if (s->enabled && s->down.enabled && !down_was) omx_dyn_state_init(&s->down_st, 1u);
  if (s->enabled && s->up.enabled && !up_was) omx_dyn_state_init(&s->up_st, 1u);
  OMX_INVARIANT(!(s->bypass && s->enabled), "bypassed-is-not-enabled");
  OMX_POST(s->down.gc.ratio >= 1.0f && s->up.gc.ratio >= 1.0f && s->up.gc.range_db >= 0.0f, "row-inside-the-laws");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "leveler/instance-run"
/**
 * THE AUDIO CALLBACK'S WHOLE SHARE: the engaged slots over both legs, in to out. `in_*` and `out_*`
 * may alias. Not ready, bypassed or an amount of 0 is the identity and moves no state.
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
static inline void omx_leveler_instance_run(OmxLevelerInstance *s, const float *in_l, const float *in_r, float *out_l,
                                            float *out_r, uint32_t n) {
  if (!omx_instance_through_engaged(in_l, in_r, out_l, out_r, n, s && s->ready && !s->bypass)) return;
  if (!s->enabled) return;
  omx_dynamics(out_l, out_r, n, &s->down, &s->down_st);
  omx_dynamics(out_l, out_r, n, &s->up, &s->up_st);
  OMX_POST(omx_block_pair_finite(out_l, out_r, n), "finite-out");
}
#undef OMX_CONTRACT_STAGE

/** The frames of latency the instance introduces: none.
 * @param s The instance.
 * @return 0.
 * @thread audio */
static inline uint32_t omx_leveler_instance_latency(const OmxLevelerInstance *s) {
  (void)s;
  return 0u;
}

#endif /* OMX_DSP_FX_LEVELER_INSTANCE_H */
