// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file loudlevel_instance.h
 * @brief A leveler to a loudness target: a hand on a fader, reading BS.1770 loudness (loudness.h).
 *
 * The input is measured K-weighted, over the chosen window; every 10 ms (a loudness sub-block) the gain
 * wants `target − L`, inside ±rangeDb, and walks there at speedDbPerS. Under gateLufs, or before the
 * window has filled, the gain holds. Between two ticks it moves by omx_ramp's line, so a block cut
 * changes no sample. The measure is ahead of the gain: there is no loop, and the settled level is the
 * target whatever the speed.
 *
 * Console use: a speech or a playback strip, MAIN or a recording or streaming feed held at a house
 * loudness (-23 LUFS broadcast, -16 a stream). LATENCY IS ZERO. A range of 0 and a bypass are the input,
 * bit for bit. Nothing is allocated; every word of state is in {@link OmxLoudlevelInstance}.
 */
#ifndef OMX_DSP_FX_LOUDLEVEL_INSTANCE_H
#define OMX_DSP_FX_LOUDLEVEL_INSTANCE_H

#include <stdint.h>
#include <string.h>

#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/laws.h>
#include <omx-dsp/loudness.h>
#include <omx-dsp/param.h>
#include <omx-dsp/ramp.h>
#include <omx-dsp/units.h>
#include <omx-dsp/definitions.h>

/** @brief Audio legs in and out: TWO, a stereo pair. */
#define OMX_LOUDLEVEL_INSTANCE_CHANNELS 2

/** @brief One instance: the loudness meter, the resolved controls and the gain cursor it walks per tick.
 * @invariant `a-tick-ahead`: once ready, 1 to `tick` samples are left in the running tick, so run() always advances. */
typedef struct {
  /** The sample rate init bound the instance to, Hz. */
  float sr;
  /** The BS.1770 loudness meter over both legs; run() feeds it the input before the gain. */
  struct omx_loudness meter;
  /** targetLufs as resolved, LUFS: the loudness a tick walks the gain toward. */
  float target, range, step_db, gate; /**< the controls; step_db is the walk per tick */
  /** The window choice's index, OMX_LOUDLEVEL_WINDOWS: momentary (400 ms) or short (3 s). */
  int win;
  float gain_db;  /**< the cursor, dB */
  float gain_lin; /**< the cursor, linear, where the running ramp stands */
  float ramp_end; /**< the gain the running tick ends on, linear */
  float ramp_step; /**< the running tick's step per sample */
  uint32_t tick;  /**< samples in a tick */
  uint32_t left;  /**< samples left in the running tick */
  uint32_t ticks; /**< ticks since the meter started, up to the longest window */
  float lufs;     /**< the loudnessLufs readout */
  /** Non-zero while bypassed, as the last resolve() set it; run() then leaves the output as the input, bit for bit. */
  int bypass;
  /** Non-zero while the effect has something to do: not bypassed, and a range above 0; while zero, run() moves no state. */
  int enabled;
  /** Non-zero once init bound the instance to a usable rate; while zero, resolve() does nothing and run() leaves the output as the input. */
  int ready;
} OmxLoudlevelInstance;

/** @var OmxLoudlevelInstance::range
 * rangeDb as resolved, dB, 0 to 24: the most a tick moves the gain either way; 0 keeps the instance disengaged. */
/** @var OmxLoudlevelInstance::step_db
 * The walk per tick, dB: speedDbPerS over OMX_LOUDNESS_SUBBLOCKS_PER_S ticks a second. */

static inline void omx_loudlevel_instance_resolve(OmxLoudlevelInstance *s, int bypass, float target_lufs, float range_db,
                                                  float speed_db_per_s, float gate_lufs, int window);

/** The meter and the gain from the start: the engage edge.
 * @param s The instance; its meter, gain cursor, ramp, tick count and readout are reset.
 * @thread audio */
static inline void omx_loudlevel_instance_restart(OmxLoudlevelInstance *s) {
  omx_loudness_reset(&s->meter);
  s->gain_db = 0.0f;
  s->gain_lin = 1.0f;
  s->ramp_end = 1.0f;
  s->ramp_step = 0.0f;
  s->left = s->tick;
  s->ticks = 0u;
  s->lufs = (float)OMX_LOUDNESS_ABSOLUTE_GATE_LUFS;
}

/** Bind an instance to its rate. Returns 1 when usable, 0 when not: the rate must be one of the oracle
 * set. It comes up at its declared defaults, a range of 0. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, one of the oracle set.
 * @return 1 when usable, 0 when not: a rate the console does not declare (the oracle set, 32 to 192 kHz) is refused, `ready` stays clear and run() is the identity.
 * @thread control */
static inline int omx_loudlevel_instance_init(OmxLoudlevelInstance *s, float sr) {
  if (!omx_instance_bind(s, sizeof(*s), sr)) return 0;
  s->sr = sr;
  s->ready = 1;
  s->tick = (uint32_t)sr / OMX_LOUDNESS_SUBBLOCKS_PER_S;
  omx_loudness_init(&s->meter, sr, 2u, NULL);
  omx_loudlevel_instance_restart(s);
  omx_loudlevel_instance_resolve(s, 0, (float)OMX_LOUDLEVEL_TARGET_LUFS_RANGE_DEFAULT, (float)OMX_LOUDLEVEL_RANGE_DB_RANGE_DEFAULT,
                                 (float)OMX_LOUDLEVEL_SPEED_DB_PER_S_RANGE_DEFAULT, (float)OMX_LOUDLEVEL_GATE_LUFS_RANGE_DEFAULT,
                                 (int)OMX_LOUDLEVEL_WINDOWS_DEFAULT);
  return 1;
}

#define OMX_CONTRACT_STAGE "loudlevel/instance-resolve"
/**
 * Resolve the host's control values for one cycle. `bypass` non-zero makes run() the identity. The
 * arguments are the kernel's contract controls in their declared order: a travel clamped, a non-finite one
 * reading as its default; the window its index, one outside the set reading as its default. A face that
 * comes back into use starts over.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity.
 * @param target_lufs targetLufs, -40 to -6 dB, default -23: The loudness the face holds the signal at, LUFS (BS.1770,
 *        K-weighted).
 * @param range_db rangeDb, 0 to 24 dB, default 0: The most the face moves the signal, dB, either way.
 * @param speed_db_per_s speedDbPerS, 0.1 to 6 dB, default 1: How fast the gain walks, dB per second.
 * @param gate_lufs gateLufs, OMX_BS1770_ABSOLUTE_GATE_LUFS to -30 dB, default -50: Under this the gain holds: a pause
 *        is not a quiet passage, and the leveler must not ride up the room between sentences.
 * @param window window, the place in momentary, short (0 to 1), default short: What the loudness is measured over, in
 *        the order of the integer the kernel reads: momentary, 400 ms; short, 3 s.
 * @pre none (a null or not-ready instance is left as it is, and every control is clamped into its travel).
 * @post `controls-inside-the-travels`: the per-tick step above 0 and the range not negative.
 * @thread audio
 */
static inline void omx_loudlevel_instance_resolve(OmxLoudlevelInstance *s, int bypass, float target_lufs, float range_db,
                                                  float speed_db_per_s, float gate_lufs, int window) {
  if (!s || !s->ready) return;
  const float tg = omx_clamp_or(target_lufs, (float)OMX_LOUDLEVEL_TARGET_LUFS_RANGE_MIN, (float)OMX_LOUDLEVEL_TARGET_LUFS_RANGE_MAX,
                                (float)OMX_LOUDLEVEL_TARGET_LUFS_RANGE_DEFAULT);
  const float rg = omx_clamp_or(range_db, (float)OMX_LOUDLEVEL_RANGE_DB_RANGE_MIN, (float)OMX_LOUDLEVEL_RANGE_DB_RANGE_MAX,
                                (float)OMX_LOUDLEVEL_RANGE_DB_RANGE_DEFAULT);
  const float sp = omx_clamp_or(speed_db_per_s, (float)OMX_LOUDLEVEL_SPEED_DB_PER_S_RANGE_MIN,
                                (float)OMX_LOUDLEVEL_SPEED_DB_PER_S_RANGE_MAX, (float)OMX_LOUDLEVEL_SPEED_DB_PER_S_RANGE_DEFAULT);
  const float gt = omx_clamp_or(gate_lufs, (float)OMX_LOUDLEVEL_GATE_LUFS_RANGE_MIN, (float)OMX_LOUDLEVEL_GATE_LUFS_RANGE_MAX,
                                (float)OMX_LOUDLEVEL_GATE_LUFS_RANGE_DEFAULT);
  const int wn = window >= 0 && window < (int)OMX_LOUDLEVEL_WINDOWS_COUNT ? window : (int)OMX_LOUDLEVEL_WINDOWS_DEFAULT;
  const int was = s->enabled;
  s->target = tg;
  s->range = rg;
  s->step_db = sp / (float)OMX_LOUDNESS_SUBBLOCKS_PER_S;
  s->gate = gt;
  s->win = wn;
  s->bypass = bypass ? 1 : 0;
  s->enabled = !s->bypass && rg > 0.0f;
  if (s->enabled && !was) omx_loudlevel_instance_restart(s);
  OMX_POST(s->step_db > 0.0f && s->range >= 0.0f, "controls-inside-the-travels");
}
#undef OMX_CONTRACT_STAGE

/** One tick's decision: read the window and open the next ramp. RT-safe: arithmetic and one log.
 * @param s The instance; run() calls this as each tick's last sample is processed.
 * @thread audio */
static inline void omx_loudlevel_tick(OmxLoudlevelInstance *s) {
  const uint32_t full = s->win == (int)OMX_LOUDLEVEL_WINDOWS_MOMENTARY ? OMX_LOUDNESS_MOMENTARY : OMX_LOUDNESS_SHORT_TERM;
  if (s->ticks < full) s->ticks++;
  const double ms = s->win == (int)OMX_LOUDLEVEL_WINDOWS_MOMENTARY ? omx_loudness_momentary_ms(&s->meter) : omx_loudness_short_term_ms(&s->meter);
  s->lufs = ms > 0.0 ? (float)omx_loudness_lufs(ms) : (float)OMX_LOUDNESS_ABSOLUTE_GATE_LUFS;
  int moving = 0; /* no deadband: the walk is a plain slew to the want, and holds no state of its own */
  (void)omx_loudness_walk(&s->gain_db, &moving, s->ticks >= full && s->lufs > s->gate, s->lufs, s->target, s->range, s->range,
                          0.0f, s->step_db);
  s->gain_lin = s->ramp_end;
  s->ramp_end = omx_db_to_lin(s->gain_db);
  s->ramp_step = (s->ramp_end - s->gain_lin) / (float)s->tick;
  s->left = s->tick;
}

#define OMX_CONTRACT_STAGE "loudlevel/instance-run"
/**
 * THE AUDIO CALLBACK'S WHOLE SHARE: the meter over the input, the gain over both legs, in to out.
 * `in_*` and `out_*` may alias. Not ready, bypassed or a range of 0 is the identity and moves no state.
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
static inline void omx_loudlevel_instance_run(OmxLoudlevelInstance *s, const float *in_l, const float *in_r, float *out_l,
                                              float *out_r, uint32_t n) {
  if (!omx_instance_through_engaged(in_l, in_r, out_l, out_r, n, s && s->ready && !s->bypass)) return;
  if (!s->enabled) return;
  uint32_t o = 0u;
  while (o < n) {
    const uint32_t m = n - o < s->left ? n - o : s->left;
    const float *const legs[2] = {out_l + o, out_r + o};
    omx_loudness_process_energy(&s->meter, legs, m); /* the leveler reads no peak */
    const uint32_t done = s->tick - s->left;
    for (uint32_t i = 0; i < m; i++) {
      const float g = s->gain_lin + s->ramp_step * (float)(done + i);
      out_l[o + i] *= g;
      out_r[o + i] *= g;
    }
    s->left -= m;
    o += m;
    if (s->left == 0u) omx_loudlevel_tick(s);
  }
  OMX_INVARIANT(s->left >= 1u && s->left <= s->tick, "a-tick-ahead");
  OMX_POST(omx_block_pair_finite(out_l, out_r, n), "finite-out");
}
#undef OMX_CONTRACT_STAGE

/** The loudnessLufs readout: what the detector reads now, before the gain.
 * @param s The instance; null reads 0.
 * @return The window's loudness at the last tick, LUFS; OMX_LOUDNESS_ABSOLUTE_GATE_LUFS while it has read nothing.
 * @thread audio */
static inline float omx_loudlevel_instance_loudness_lufs(const OmxLoudlevelInstance *s) { return s ? s->lufs : 0.0f; }

/** The gainDb readout: the gain the running tick walks to, dB.
 * @param s The instance; null reads 0.
 * @return The gain cursor, dB; each tick walks it at most step_db toward a want held inside plus or minus rangeDb.
 * @thread audio */
static inline float omx_loudlevel_instance_gain_db(const OmxLoudlevelInstance *s) { return s ? s->gain_db : 0.0f; }

/** The frames of latency the instance introduces: none.
 * @param s The instance.
 * @return 0.
 * @thread audio */
static inline uint32_t omx_loudlevel_instance_latency(const OmxLoudlevelInstance *s) {
  (void)s;
  return 0u;
}

#endif /* OMX_DSP_FX_LOUDLEVEL_INSTANCE_H */
