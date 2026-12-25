/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
 *
 * limiter_instance.h — the precision limiter as a plugin instance: the shell's core, with no
 * format in it. The same shape as chorus_instance.h (one C core, N shells): the core is
 * `limiter.h`'s `omx_limiter_process`, THE SAME INLINE the console's limiter stage runs, and
 * this file adds no DSP to it. It adds what a host's port model needs and the atom does not carry:
 *
 *   1. MEMORY. `struct omx_limiter_state` reads four rings and an index ring; the instance OWNS
 *      them, inline, sized for the longest declared look-ahead at the highest declared rate
 *      (OMX_LIMITER_INSTANCE_CAP), and arms the kernel over the first
 *      omx_limiter_instance_cap_for(sr) of them. Nothing is allocated, at init or after; a rate
 *      the inline rings cannot serve is refused at init.
 *   2. RESOLVE. omx_limiter_instance_resolve() takes the kernel's contract controls in their
 *      declared order and user units (dBFS, ms, ms) and clamps each into its declared travel
 *      (OMX_LIMITER_*, definitions.h; a non-finite word reads as the declared default).
 *      The look-ahead is the state's geometry, not an atom word: when it moves by a frame the
 *      state is re-armed (omx_limiter_init: a bounded pass over the instance's rings, no
 *      allocation), the gain restarts at unity and the latency changes.
 *   3. IN -> OUT. The kernel works IN PLACE; run() copies in to out where they differ (they may
 *      alias) and runs the kernel on out. Identity when bypassed or not ready.
 *
 * LATENCY IS PUBLISHED: omx_limiter_instance_latency() answers the armed state's `T = U + D`
 * frames while engaged and 0 while bypassed (the kernel's disabled path delays nothing), so a host
 * reads it after every resolve. Re-engaging from bypass re-arms the state, so a re-enabled limiter
 * does not release a gain or replay audio held before the bypass.
 *
 * No mutable globals: every word of state is in the caller's {@link OmxLimiterInstance}. The state
 * points into the instance's own rings, so an instance is initialised where it lives and is never
 * copied after init.
 */
/**
 * @file limiter_instance.h
 * @brief the precision limiter as a plugin instance: the shell's core, with no format in it. The same shape as chorus_instance.h (one C core, N shells): the core is `limiter.h`'s `omx_limiter_process`, THE SAME INLINE the console's limiter stage runs, and this file adds no DSP to it.
 */
#ifndef OMX_DSP_FX_LIMITER_INSTANCE_H
#define OMX_DSP_FX_LIMITER_INSTANCE_H

#include <stdint.h>
#include <string.h>

#include <omx-dsp/fx/limiter.h>
#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/param.h>

/** The face's channel count: a stereo pair, one linked gain. */
#define OMX_LIMITER_INSTANCE_CHANNELS 2

/** The highest rate, Hz, the inline rings are sized for: the top of the declared rate set. */
#define OMX_LIMITER_INSTANCE_RATE_MAX 192000u
/** The inline ring length: the longest declared look-ahead (rounded up to a whole ms) at
 * OMX_LIMITER_INSTANCE_RATE_MAX, plus the detector's delay and guard with room to spare; init
 * refuses a rate whose omx_limiter_cap() exceeds it. */
#define OMX_LIMITER_INSTANCE_CAP \
  (((uint32_t)(OMX_LIMITER_LOOKAHEAD_MS_MAX) + 1u) * (OMX_LIMITER_INSTANCE_RATE_MAX / 1000u) + 64u)

/** One instance. It owns its rings; the kernel is armed over the first `cap` of them. */
typedef struct {
  float sr;                                 /**< The sample rate the instance is bound to, Hz. */
  struct omx_limiter atom;                  /**< The kernel's atom as last resolved. */
  struct omx_limiter_state state;           /**< The kernel's state, armed over `mem` and `idx`. */
  float mem[4u * OMX_LIMITER_INSTANCE_CAP]; /**< The kernel's float rings, the instance's own: omx_limiter_mem_floats() of `cap` used. */
  uint32_t idx[OMX_LIMITER_INSTANCE_CAP];   /**< The kernel's index ring, the instance's own: `cap` used. */
  uint32_t cap;                             /**< The ring length the kernel is armed over: omx_limiter_instance_cap_for(). */
  /** The look-ahead, ms, the state is armed at. */
  float lookahead_ms;
  /** The previous cycle's engaged flag, so a bypass->engaged edge can re-arm the state. */
  int was_engaged;
  int ready; /**< 1 after a successful omx_limiter_instance_init(); 0 makes run() the identity. */
} OmxLimiterInstance;

/** @brief The ring length every declared look-ahead fits at `sr`: how much of the inline rings the
 * kernel uses (omx_limiter_mem_floats() of it in floats and as many indices).
 * @param sr The sample rate, Hz.
 * @return The ring length, frames.
 * @thread audio */
static inline uint32_t omx_limiter_instance_cap_for(float sr) { return omx_limiter_cap(sr); }

#define OMX_CONTRACT_STAGE "limiter/instance-init"
/**
 * @brief Bind an instance to its rate, over its own rings. The state is armed at the declared default
 * look-ahead. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, one the console declares.
 * @return 1 when usable, 0 when not: the kernel is defined at the declared rates only, so any other
 *         rate is refused, as is one the inline rings cannot hold; `ready` stays clear and run() is
 *         the identity.
 * @pre `instance-aligned`: `s` is NULL (refused) or aligned for its type.
 * @post `ring-holds-the-lookahead`: a usable instance's ring is at least two samples longer than its look-ahead.
 * @note A bounded pass over the instance, no allocation, no lock: a mixer's output guard arms its own instance on
 *       the audio thread when the rate changes.
 * @thread audio
 */
static inline int omx_limiter_instance_init(OmxLimiterInstance *s, float sr) {
  OMX_PRE((uintptr_t)s % OMXDSP_ALIGNOF(OmxLimiterInstance) == 0u, "instance-aligned");
  if (!omx_instance_bind(s, sizeof(*s), sr)) return 0;
  const uint32_t cap = omx_limiter_instance_cap_for(sr);
  if (cap > OMX_LIMITER_INSTANCE_CAP || omx_limiter_mem_floats(cap) > 4u * OMX_LIMITER_INSTANCE_CAP) return 0;
  s->sr = sr;
  s->cap = cap;
  s->lookahead_ms = OMX_LIMITER_LOOKAHEAD_MS_DEFAULT;
  omx_limiter_init(&s->state, s->lookahead_ms, sr, s->mem, s->idx, cap);
  s->atom.ceiling_db = OMX_LIMITER_CEILING_DB_DEFAULT;
  s->atom.release_ms = OMX_LIMITER_RELEASE_MS_DEFAULT;
  s->ready = 1;
  OMX_POST(s->cap >= s->state.t + 2u, "ring-holds-the-lookahead");
  return 1;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "limiter/instance-resolve"
/**
 * @brief Resolve the host's control-port values into the kernel's atom for one cycle. The arguments are
 * the kernel's contract controls, in their declared order and user units, each clamped into its
 * declared travel, a non-finite word reading as the declared default. A look-ahead that lands on
 * another frame count, or a bypass->engaged edge, re-arms the state. A null or not-ready instance is
 * refused and nothing changes.
 * @param s The instance.
 * @param bypass Non-zero disables the atom: run() is then the identity.
 * @param ceiling_db The ceiling, dBFS true peak, inside LIMITER_CEILING_DB's travel.
 * @param lookahead_ms The look-ahead, ms, inside LIMITER_LOOKAHEAD_MS's travel; the latency follows it.
 * @param release_ms The release, ms, inside LIMITER_RELEASE_MS's travel.
 * @post `atom-meets-the-kernel-preconditions`: the ceiling and the release inside their travels, and the ring at
 *       least two samples longer than the look-ahead.
 * @thread audio
 */
static inline void omx_limiter_instance_resolve(OmxLimiterInstance *s, int bypass, float ceiling_db,
                                                float lookahead_ms, float release_ms) {
  if (!s || !s->ready) return;
  /* CONTRACT (omx_contract.h). The atom this leaves behind satisfies every PRE
   * omx_limiter_process states, whatever the host's ports held. */
  const int engaged = bypass ? 0 : 1;
  lookahead_ms = omx_clamp_or(lookahead_ms, OMX_LIMITER_LOOKAHEAD_MS_MIN, OMX_LIMITER_LOOKAHEAD_MS_MAX,
                              OMX_LIMITER_LOOKAHEAD_MS_DEFAULT);
  const int moved = omx_limiter_lookahead_frames(lookahead_ms, s->sr) != s->state.d;
  if ((engaged && !s->was_engaged) || moved)
    omx_limiter_init(&s->state, lookahead_ms, s->sr, s->mem, s->idx, s->cap);
  s->lookahead_ms = lookahead_ms;
  s->was_engaged = engaged;
  struct omx_limiter *o = &s->atom;
  o->enabled = engaged;
  o->ceiling_db = omx_clamp_or(ceiling_db, OMX_LIMITER_CEILING_DB_MIN, OMX_LIMITER_CEILING_DB_MAX,
                               OMX_LIMITER_CEILING_DB_DEFAULT);
  o->release_ms = omx_clamp_or(release_ms, OMX_LIMITER_RELEASE_MS_MIN, OMX_LIMITER_RELEASE_MS_MAX,
                               OMX_LIMITER_RELEASE_MS_DEFAULT);
  OMX_POST(o->ceiling_db >= OMX_LIMITER_CEILING_DB_MIN && o->ceiling_db <= OMX_LIMITER_CEILING_DB_MAX &&
               o->release_ms >= OMX_LIMITER_RELEASE_MS_MIN && o->release_ms <= OMX_LIMITER_RELEASE_MS_MAX &&
               s->cap >= s->state.t + 2u,
           "atom-meets-the-kernel-preconditions");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "limiter/instance-run"
/**
 * @brief THE AUDIO CALLBACK'S WHOLE SHARE: copy in to out where they differ, run the console's kernel
 * in place on out. `in_*` and `out_*` may alias. Not ready, or bypassed, is the identity.
 * @param s The instance; null, not ready or bypassed copies in to out.
 * @param in_l The left input, `n` frames.
 * @param in_r The right input, `n` frames.
 * @param out_l The left output, `n` frames, may be `in_l`.
 * @param out_r The right output, `n` frames, may be `in_r`.
 * @param n The block length, frames; a null port or 0 touches nothing.
 * @thread audio
 */
static inline void omx_limiter_instance_run(OmxLimiterInstance *s, const float *in_l, const float *in_r,
                                            float *out_l, float *out_r, uint32_t n) {
  OMX_INSTANCE_RUN_IN_PLACE(s, in_l, in_r, out_l, out_r, n, omx_limiter_process(out_l, out_r, n, &s->atom, &s->state));
}
#undef OMX_CONTRACT_STAGE

/** @brief The frames of latency the instance introduces now.
 * @param s The instance.
 * @return The armed state's look-ahead `T`, frames, while engaged; 0 while bypassed, not ready or null.
 * @thread audio */
static inline uint32_t omx_limiter_instance_latency(const OmxLimiterInstance *s) {
  if (!s || !s->ready || !s->atom.enabled) return 0u;
  return omx_limiter_latency(&s->state);
}

#endif /* OMX_DSP_FX_LIMITER_INSTANCE_H */
