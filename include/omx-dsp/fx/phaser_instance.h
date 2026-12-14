/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
 *
 * omx_phaser_instance.h — the native phaser as a plugin instance: the shell's core, with no format
 * in it. The same shape as omx_tremolo_instance.h (one C core, N shells): the core is
 * `omx_phaser.h`'s `omx_phaser_process`, THE SAME INLINE the console's phaser stage runs, and this
 * file adds no DSP to it. It adds what a host's port model needs and the atom does not carry:
 *
 *   1. RESOLVE. omx_phaser_instance_resolve() takes the kernel's contract controls in their
 *      declared order and user units (Hz, Hz, octaves, a section count, a signed resonance,
 *      percent) and turns them into the atom: `lfo_inc = omx_lfo_inc(rate_hz, sr)`, the section
 *      count rounded to the nearest even member, mix over 100. Every knob is clamped through
 *      omx_param into its declared travel (PHASER_*_RANGE, omxdsp_definitions.h): a foreign
 *      host's port is not the console's codec, and a non-finite word reads as the declared default.
 *   2. IN -> OUT. The kernel works IN PLACE; run() copies in to out where they differ (they may
 *      alias) and runs the kernel on out. Identity when bypassed or not ready.
 *
 * Re-engaging from bypass CLEARS the state (sections, feedback words, oscillator, ramp), so a
 * re-enabled phaser does not ring a resonance built before the bypass. LATENCY IS ZERO: the dry
 * path is frame-aligned with the input. The state is inline; nothing is caller-owned.
 *
 * No mutable globals: every word of state is in the caller's {@link OmxPhaserInstance}.
 */
/**
 * @file omx_phaser_instance.h
 * @brief the native phaser as a plugin instance: the shell's core, with no format in it. The same shape as omx_tremolo_instance.h (one C core, N shells): the core is `omx_phaser.h`'s `omx_phaser_process`, THE SAME INLINE the console's phaser stage runs, and this file adds no DSP to it.
 */
#ifndef OMX_DSP_FX_PHASER_INSTANCE_H
#define OMX_DSP_FX_PHASER_INSTANCE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <omx-dsp/fx/phaser.h>
#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/param.h>

/** @brief Audio legs in and out: TWO, a stereo pair. */
#define OMX_PHASER_INSTANCE_CHANNELS 2
/** @brief The latency the instance reports to its host, frames: none. */
#define OMX_PHASER_INSTANCE_LATENCY_FRAMES 0.0f

/** Port defaults: the declaration's (PHASER_*_RANGE.default). */
#define OMX_PHASER_INSTANCE_RATE_HZ_DEFAULT ((float)OMX_PHASER_RATE_RANGE_DEFAULT)
/** @brief The baseHz port's default, Hz (PHASER_BASE_RANGE.default). */
#define OMX_PHASER_INSTANCE_BASE_HZ_DEFAULT ((float)OMX_PHASER_BASE_RANGE_DEFAULT)
/** @brief The depthOct port's default, octaves (PHASER_DEPTH_RANGE.default). */
#define OMX_PHASER_INSTANCE_DEPTH_OCT_DEFAULT ((float)OMX_PHASER_DEPTH_RANGE_DEFAULT)
/** @brief The stages port's default, sections per leg (PHASER_STAGES_RANGE.default). */
#define OMX_PHASER_INSTANCE_STAGES_DEFAULT ((float)OMX_PHASER_STAGES_RANGE_DEFAULT)
/** @brief The feedback port's default, signed (PHASER_FEEDBACK_RANGE.default). */
#define OMX_PHASER_INSTANCE_FEEDBACK_DEFAULT ((float)OMX_PHASER_FEEDBACK_RANGE_DEFAULT)
/** @brief The mix port's default, percent (PHASER_MIX_RANGE.default). */
#define OMX_PHASER_INSTANCE_MIX_DEFAULT ((float)OMX_PHASER_MIX_RANGE_DEFAULT)

/** One instance: the atom the host's ports resolve to and the state it drives. */
typedef struct {
  /** The sample rate init bound the instance to, Hz. */
  float sr;
  /** The kernel's controls as resolve() last resolved them; run() hands them to the kernel's process. */
  struct omx_phaser atom;
  /** The kernel's running state, carried from block to block and handed to its process with the atom. */
  struct omx_phaser_state state;
  /** The previous cycle's engaged flag, so a bypass->engaged edge can clear the state. */
  int was_engaged;
  /** Non-zero once init bound the instance to a usable rate; while zero, resolve() does nothing and run() leaves the output as the input. */
  int ready;
} OmxPhaserInstance;

/**
 * Bind an instance to its rate. Returns 1 when usable, 0 when not (a refused init leaves `ready`
 * clear and run() is the identity). The rate must be finite and high enough that the sweep's
 * declared top (OMX_PHASER_F_TOP_HZ) stays below Nyquist, the kernel's own precondition.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, positive and finite, above twice OMX_PHASER_F_TOP_HZ.
 * @return 1 when usable, 0 when not: a null instance or a rate that is not positive and finite, or whose Nyquist does not clear the sweep's top, leaves `ready` clear and run() the identity.
 * @thread control
 */
static inline int omx_phaser_instance_init(OmxPhaserInstance *s, float sr) {
  if (!s) return 0;
  memset(s, 0, sizeof(*s));
  if (!(sr > 0.0f) || sr - sr != 0.0f || !((float)OMX_PHASER_F_TOP_HZ < 0.5f * sr)) return 0;
  s->sr = sr;
  omx_phaser_state_init(&s->state);
  s->atom.stages = (int)OMX_PHASER_STAGES_RANGE_DEFAULT;
  s->ready = 1;
  return 1;
}

#define OMX_CONTRACT_STAGE "phaser/instance-resolve"
/**
 * Resolve the host's control-port values into the kernel's atom for one cycle. `bypass` non-zero
 * disables the atom. The arguments are the kernel's contract controls, in their declared order and
 * user units: `rate_hz` (Hz), `base_hz` (Hz), `depth_oct` (octaves), `stages` (a section count,
 * rounded to the nearest even member), `feedback` (signed) and `mix` (percent), each clamped into
 * its declared travel, a non-finite word reading as the declared default.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity.
 * @param rate_hz rateHz, 0.05 to 5 Hz, default 0.5: The phaser's sweep speed.
 * @param base_hz baseHz, 50 to 2000 Hz, default 200: The phaser's lowest centre frequency; the sweep runs upward from
 *        it.
 * @param depth_oct depthOct, 0 to 6 oct, default 4: The sweep's span above `base`, in octaves; 0 is a static phaser at
 *        `base`.
 * @param stages stages, 2 to 12, default 6: The phaser's section count per leg — EVEN, 2 … 12 (two sections per notch).
 * @param feedback feedback, -0.9 to 0.9, default 0.4: The phaser's SIGNED resonance.
 * @param mix mix, 0 to 100 \%, default 50: The phaser's wet/dry, as an instance of DRIVE_MIX_RANGE: 50 \%, where the
 *        notch is complete.
 * @post `atom-meets-the-kernel-preconditions`: a legal stage count, the feedback's magnitude at most
 *       OMX_PHASER_FB_MAX, the mix inside [0, 1], the base above 0 Hz, the depth not negative and the oscillator's
 *       increment inside [0, 1).
 * @thread audio
 */
static inline void omx_phaser_instance_resolve(OmxPhaserInstance *s, int bypass, float rate_hz,
                                               float base_hz, float depth_oct, float stages,
                                               float feedback, float mix) {
  if (!s || !s->ready) return;
  /* CONTRACT (omx_contract.h). The atom this leaves behind satisfies every PRE
   * omx_phaser_process states, whatever the host's ports held. */
  const int engaged = bypass ? 0 : 1;
  if (engaged && !s->was_engaged) omx_phaser_state_init(&s->state);
  s->was_engaged = engaged;
  struct omx_phaser *o = &s->atom;
  o->enabled = engaged;
  o->lfo_inc = omx_lfo_inc(omx_clamp_or(rate_hz, (float)OMX_PHASER_RATE_RANGE_MIN,
                                        (float)OMX_PHASER_RATE_RANGE_MAX,
                                        OMX_PHASER_INSTANCE_RATE_HZ_DEFAULT),
                           s->sr);
  o->base_hz = omx_clamp_or(base_hz, (float)OMX_PHASER_BASE_RANGE_MIN, (float)OMX_PHASER_BASE_RANGE_MAX,
                            OMX_PHASER_INSTANCE_BASE_HZ_DEFAULT);
  o->depth_oct = omx_clamp_or(depth_oct, (float)OMX_PHASER_DEPTH_RANGE_MIN,
                              (float)OMX_PHASER_DEPTH_RANGE_MAX, OMX_PHASER_INSTANCE_DEPTH_OCT_DEFAULT);
  const float n = omx_clamp_or(stages, (float)OMX_PHASER_STAGES_RANGE_MIN, (float)OMX_PHASER_STAGES_RANGE_MAX,
                               OMX_PHASER_INSTANCE_STAGES_DEFAULT);
  o->stages = omx_phaser_stages_run(2 * (int)lrintf(0.5f * n));
  o->feedback = omx_clamp_or(feedback, (float)OMX_PHASER_FEEDBACK_RANGE_MIN,
                             (float)OMX_PHASER_FEEDBACK_RANGE_MAX, OMX_PHASER_INSTANCE_FEEDBACK_DEFAULT);
  o->mix = 0.01f * omx_clamp_or(mix, (float)OMX_PHASER_MIX_RANGE_MIN, (float)OMX_PHASER_MIX_RANGE_MAX,
                                OMX_PHASER_INSTANCE_MIX_DEFAULT);
  OMX_POST(omx_phaser_stages_legal(o->stages) && fabsf(o->feedback) <= OMX_PHASER_FB_MAX &&
               o->mix >= 0.0f && o->mix <= 1.0f && o->base_hz > 0.0f && o->depth_oct >= 0.0f &&
               o->lfo_inc >= 0.0f && o->lfo_inc < 1.0f,
           "atom-meets-the-kernel-preconditions");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "phaser/instance-run"
/**
 * THE AUDIO CALLBACK'S WHOLE SHARE: copy in to out where they differ, run the console's kernel
 * in place on out. `in_*` and `out_*` may alias. Not ready, or bypassed, is the identity.
 * @param s The instance; null, not ready or bypassed leaves `out_*` holding `in_*`.
 * @param in_l The left input, `n` frames.
 * @param in_r The right input, `n` frames.
 * @param out_l The left output, `n` frames, may be `in_l`.
 * @param out_r The right output, `n` frames, may be `in_r`.
 * @param n The block length, frames; a null port or 0 touches nothing.
 * @thread audio
 */
static inline void omx_phaser_instance_run(OmxPhaserInstance *s, const float *in_l,
                                           const float *in_r, float *out_l, float *out_r,
                                           uint32_t n) {
  OMX_INSTANCE_RUN_IN_PLACE(s, in_l, in_r, out_l, out_r, n, omx_phaser_process(out_l, out_r, n, &s->atom, &s->state, s->sr));
}
#undef OMX_CONTRACT_STAGE

/** The frames of latency the instance introduces: none, at every rate.
 * @param s The instance.
 * @return 0.
 * @thread audio */
static inline uint32_t omx_phaser_instance_latency(const OmxPhaserInstance *s) {
  (void)s;
  return 0u;
}

#endif /* OMX_DSP_FX_PHASER_INSTANCE_H */
