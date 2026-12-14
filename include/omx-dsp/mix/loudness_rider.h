// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file omx_loudness_rider.h
 * @brief A bus's loudness rider: a slow gain at the head of a bus that holds the bus at a target
 *        loudness, read feed-forward from the bus's own sum before the gain.
 *
 * Every 10 ms (a loudness sub-block) the rider reads its input: while the momentary loudness is above
 * both the absolute gate and `target − gateLu`, the input is the gated 3 s window
 * (omx_loudness_gated_window_ms(), the same gate, over the blocks measured since the gate last opened:
 * the first reading after a pause waits for one whole 400 ms block) and the gain walks by
 * omx_loudness_walk(): it wants
 * `target − L_in` inside `[−maxCut, +maxBoost]`, rests while that is within `±hold` of it, otherwise
 * walks at `speed` dB/s and comes to rest on arrival. Under the gate the gain freezes: a pause, a
 * silence or room tone never pumps it up. Between two ticks the gain moves on a straight line in
 * linear gain, so a block cut changes no sample.
 *
 * It is not a limiter and bounds no peak: it sits before the bus's EQ, dynamics and limiter tail.
 * LATENCY IS ZERO. A gain at rest at 0 dB is the input, bit for bit. Nothing is allocated; the state
 * (a loudness measurement of up to two legs, without its true-peak detectors) is caller-owned and
 * armed on the control thread at the graph's rate.
 *
 * Header-only. Not in omxdsp.h: include <omx-dsp/mix/loudness_rider.h>.
 */
#ifndef OMX_DSP_MIX_LOUDNESS_RIDER_H
#define OMX_DSP_MIX_LOUDNESS_RIDER_H

#include <math.h>
#include <stdint.h>

#include <omx-dsp/laws.h>
#include <omx-dsp/loudness.h>
#include <omx-dsp/units.h>

/** @brief The rider's state: its measurement, its law resolved, and the gain it walks. */
struct omx_loudness_rider {
  struct omx_loudness meter; /**< The bus sum, measured before the gain. */
  float target;              /**< The loudness held, LUFS. */
  float boost;               /**< The most boost, dB. */
  float cut;                 /**< The most cut, dB. */
  float step_db;             /**< The most a tick moves the gain, dB: speed / 100. */
  float hold;                /**< The deadband, LU. */
  double gate_ms;            /**< The relative gate `target − gateLu`, as an energy. */
  float gain_db;             /**< The gain, dB, where the running tick ends. */
  float gain_lin;            /**< The linear gain the running tick starts from. */
  float ramp_end;            /**< The linear gain the running tick ends on. */
  float ramp_step;           /**< The running tick's step per sample. */
  float lufs;                /**< The last reading of the gated window, LUFS; -INFINITY while none. */
  uint32_t tick;             /**< Samples per tick: one loudness sub-block. */
  uint32_t left;             /**< Samples left in the running tick. */
  int moving;                /**< Non-zero while the gain walks. */
  int frozen;                /**< Non-zero while the gate holds the gain. */
  uint64_t open_since;       /**< The sub-block count at which the gate last opened. */
  int open;                  /**< Non-zero while the momentary loudness is above the gate. */
};

#undef OMX_CONTRACT_STAGE
#define OMX_CONTRACT_STAGE "rider/set"
/**
 * @brief Resolve the rider's law: target, range, speed, deadband and gate. Keeps the gain where it is.
 * @param r The rider, armed.
 * @param target_lufs The loudness held, LUFS (the bus's loudness target).
 * @param max_boost_db The most boost, dB, not negative.
 * @param max_cut_db The most cut, dB, not negative.
 * @param speed_db_per_s The most the gain moves a second, dB, positive.
 * @param hold_lu The deadband, LU, not negative.
 * @param gate_lu How far under the target the gate sits, LU, positive.
 * @pre `travels-in-range`.
 * @note One `pow`. Thread-safe on distinct state.
 * @thread control
 */
static inline void omx_loudness_rider_set(struct omx_loudness_rider *r, float target_lufs, float max_boost_db, float max_cut_db,
                                          float speed_db_per_s, float hold_lu, float gate_lu) {
  OMX_PRE(max_boost_db >= 0.0f && max_cut_db >= 0.0f && speed_db_per_s > 0.0f && hold_lu >= 0.0f && gate_lu > 0.0f,
          "travels-in-range");
  r->target = target_lufs;
  r->boost = max_boost_db;
  r->cut = max_cut_db;
  r->step_db = speed_db_per_s / (float)OMX_LOUDNESS_SUBBLOCKS_PER_S;
  r->hold = hold_lu;
  r->gate_ms = omx_loudness_energy((double)target_lufs - (double)gate_lu);
}
#undef OMX_CONTRACT_STAGE

/**
 * @brief Start over: the measurement empty, the gain at 0 dB and at rest.
 * @param r The rider, armed.
 * @thread audio
 */
static inline void omx_loudness_rider_restart(struct omx_loudness_rider *r) {
  omx_loudness_reset(&r->meter);
  r->gain_db = 0.0f;
  r->gain_lin = 1.0f;
  r->ramp_end = 1.0f;
  r->ramp_step = 0.0f;
  r->lufs = -INFINITY;
  r->left = r->tick;
  r->moving = 0;
  r->frozen = 1;
  r->open = 0;
  r->open_since = 0u;
}

/**
 * @brief Arm a rider of `legs` legs at `sr`, at the given law, the gain at 0 dB.
 * @param r The rider; every word is written.
 * @param sr The rate, Hz; 100 times a whole number of samples per 10 ms (every oracle rate).
 * @param legs 1 or 2.
 * @param target_lufs The loudness held, LUFS.
 * @param max_boost_db The most boost, dB.
 * @param max_cut_db The most cut, dB.
 * @param speed_db_per_s The most the gain moves a second, dB.
 * @param hold_lu The deadband, LU.
 * @param gate_lu How far under the target the gate sits, LU.
 * @note Calls `tan` and `pow`. Thread-safe on distinct state.
 * @thread control
 */
static inline void omx_loudness_rider_init(struct omx_loudness_rider *r, float sr, uint32_t legs, float target_lufs,
                                           float max_boost_db, float max_cut_db, float speed_db_per_s, float hold_lu,
                                           float gate_lu) {
  omx_loudness_init(&r->meter, sr, legs < 1u ? 1u : legs > 2u ? 2u : legs, NULL);
  r->tick = r->meter.sub_len;
  omx_loudness_rider_set(r, target_lufs, max_boost_db, max_cut_db, speed_db_per_s, hold_lu, gate_lu);
  omx_loudness_rider_restart(r);
}

/**
 * @brief One tick's decision: the gate, the reading, the walk, and the next tick's line.
 * @param r The rider; run() calls this as each tick's last sample is measured.
 * @note At most 1100 additions and two `log10`/`pow`. Thread-safe on distinct state.
 * @thread audio
 */
static inline void omx_loudness_rider_tick(struct omx_loudness_rider *r) {
  const double gate = r->gate_ms > r->meter.edge[0] ? r->gate_ms : r->meter.edge[0];
  const int open = omx_loudness_momentary_ms(&r->meter) > gate;
  if (open && !r->open) r->open_since = r->meter.subs;
  r->open = open;
  double ms = 0.0;
  if (open) ms = omx_loudness_gated_window_ms(&r->meter, r->gate_ms, r->meter.subs - r->open_since, NULL);
  r->frozen = !(ms > 0.0);
  if (!r->frozen) r->lufs = (float)omx_loudness_lufs(ms);
  (void)omx_loudness_walk(&r->gain_db, &r->moving, !r->frozen, r->lufs, r->target, r->cut, r->boost, r->hold, r->step_db);
  r->gain_lin = r->ramp_end;
  r->ramp_end = omx_db_to_lin(r->gain_db);
  r->ramp_step = (r->ramp_end - r->gain_lin) / (float)r->tick;
  r->left = r->tick;
}

#define OMX_CONTRACT_STAGE "rider/run"
/**
 * @brief Ride one block in place: measure the sum before the gain, then apply the gain's line.
 * @param r The rider, armed.
 * @param l The left (or only) leg, `n` samples, ridden in place.
 * @param rr The right leg, `n` samples, ridden in place; NULL for one leg.
 * @param n Frames; 0 touches nothing.
 * @pre `finite-in`.
 * @post `finite-out`.
 * @note The K-weighting (two biquads a leg) and one multiply a sample a leg. Thread-safe on distinct state.
 * @thread audio
 */
static inline void omx_loudness_rider_run(struct omx_loudness_rider *r, float *l, float *rr, uint32_t n) {
  OMX_PRE(omx_block_finite(l, n) && (rr == NULL || omx_block_finite(rr, n)), "finite-in");
  uint32_t o = 0u;
  while (o < n) {
    const uint32_t m = n - o < r->left ? n - o : r->left;
    const float *const legs[2] = {l + o, rr ? rr + o : NULL};
    omx_loudness_process_energy(&r->meter, legs, m);
    if (r->ramp_step != 0.0f || r->gain_lin != 1.0f) {
      const uint32_t done = r->tick - r->left;
      for (uint32_t i = 0; i < m; i++) {
        const float g = r->gain_lin + r->ramp_step * (float)(done + i);
        l[o + i] *= g;
        if (rr) rr[o + i] *= g;
      }
    }
    r->left -= m;
    o += m;
    if (r->left == 0u) omx_loudness_rider_tick(r);
  }
  OMX_POST(omx_block_finite(l, n) && (rr == NULL || omx_block_finite(rr, n)), "finite-out");
}
#undef OMX_CONTRACT_STAGE

/**
 * @brief The gain reading, dB: where the running tick ends.
 * @param r The rider.
 * @return dB.
 * @thread audio
 */
static inline float omx_loudness_rider_gain_db(const struct omx_loudness_rider *r) { return r->gain_db; }

/**
 * @brief The input reading, LUFS: the gated window at the last tick the gate was open.
 * @param r The rider.
 * @return LUFS; -INFINITY before the gate first opened.
 * @thread audio
 */
static inline float omx_loudness_rider_input_lufs(const struct omx_loudness_rider *r) { return r->lufs; }

/**
 * @brief Whether the gate holds the gain.
 * @param r The rider.
 * @return Non-zero while frozen.
 * @thread audio
 */
static inline int omx_loudness_rider_frozen(const struct omx_loudness_rider *r) { return r->frozen; }

#endif /* OMX_DSP_MIX_LOUDNESS_RIDER_H */
