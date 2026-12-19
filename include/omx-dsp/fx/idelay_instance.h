/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
 *
 * idelay_instance.h — the console's output delay: a whole-sample delay line, the loudspeaker zone's alignment as a plugin instance: the shell's core, with no format in it.
 *
 * The core is `idelay.h`'s kernel, THE SAME one the console runs, served through the generic face
 * (face.h, docs/generic-face.md): this file adds no sample arithmetic. What it adds is what a host's
 * port model needs: the kernel's one control as a `resolve` argument, an in-to-out `run`, and the
 * latency, published.
 *
 * ## The control
 *
 * `output_delay`, the idelay kernel's one control `outputDelay` (0 to 1000 ms), in ms: clamped into its declared travel, a
 * non-finite word reading as its declared come-up value, no delay. The delay is the nearest whole sample (omx_idelay_samples()); a move cross-fades the old tap into the new across one block, so a re-point never clicks.
 *
 * LATENCY IS ZERO, AND PUBLISHED: the delay IS the effect, and a host that compensated it would undo
 * it. Bypass is the identity; re-engaging from bypass clears the line, so a re-engaged delay is a fresh
 * one. No allocation, no lock; every word of state, rings included, is in the caller's
 * {@link OmxIdelayInstance}.
 */
/**
 * @file idelay_instance.h
 * @brief the console's output delay: a whole-sample delay line, the loudspeaker zone's alignment as a plugin instance: the shell's core, with no format in it.
 */
#ifndef OMX_DSP_FX_IDELAY_INSTANCE_H
#define OMX_DSP_FX_IDELAY_INSTANCE_H

#include <stdint.h>

#include <omx-dsp/idelay.h>
#include <omx-dsp/definitions.h>
#include <omx-dsp/fx/face.h>

/** @brief Audio legs in and out: TWO, a stereo pair. */
#define OMX_IDELAY_INSTANCE_CHANNELS 2
/** @brief The latency the instance reports to its host, frames: none. */
#define OMX_IDELAY_INSTANCE_LATENCY_FRAMES 0.0f

/** @brief The port default: the declared travel's floor, no delay. */
#define OMX_IDELAY_INSTANCE_OUTPUT_DELAY_DEFAULT ((float)OMX_OUTPUT_DELAY_RANGE_MIN)

/** @brief One instance: the generic face and the kernel state it serves, rings inline. Bound where it
 * lives: the face points into this struct, so it is never copied after init. */
typedef struct {
  /** The generic face over the kernel. */
  struct omx_fx_face face;
  /** The kernel's state, its rings included. */
  struct omx_idelay_kernel kernel;
} OmxIdelayInstance;

/**
 * Bind an instance to its rate: no delay, engaged. Returns 1 when usable, 0 when the kernel refuses the
 * rate (one of the nine oracle rates is taken): run() is then the identity. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz.
 * @return 1 when usable, 0 when not: a null instance or a refused rate leaves `ready` clear and run() the identity.
 * @pre none (a null instance or any rate has its answer: a refusal, never undefined).
 * @post none here: omx_fx_face_init() checks `usable-iff-ready`, the one implementation this delegates to.
 * @thread control
 */
static inline int omx_idelay_instance_init(OmxIdelayInstance *s, float sr) {
  if (!s) return 0;
  return omx_fx_face_init(&s->face, omx_idelay_desc(), &s->kernel, sr);
}

/**
 * Resolve the host's control value for one cycle. `bypass` non-zero makes run() the identity.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity.
 * @param output_delay outputDelay, 0 to 1000 ms ms: The per-destination output delay: the whole-sample delay a loudspeaker zone is aligned with, 0 to 1000 ms; 0 is the input, bit for bit.
 * @pre none (a null or not-ready instance is left as it is; any word, a non-finite one too, resolves inside the travel).
 * @post none here: omx_fx_face_resolve() checks `bypass-as-asked`.
 * @thread audio
 */
static inline void omx_idelay_instance_resolve(OmxIdelayInstance *s, int bypass, float output_delay) {
  if (!s) return;
  omx_fx_face_resolve(&s->face, bypass, &output_delay);
}

/**
 * THE AUDIO CALLBACK'S WHOLE SHARE: copy in to out where they differ, then the kernel over both legs in
 * place on out. `in_*` and `out_*` may alias. Not ready, or bypassed, is the identity.
 * @param s The instance; null, not ready or bypassed leaves `out_*` holding `in_*`.
 * @param in_l The left input, `n` frames.
 * @param in_r The right input, `n` frames.
 * @param out_l The left output, `n` frames, may be `in_l`.
 * @param out_r The right output, `n` frames, may be `in_r`.
 * @param n The block length, frames; a null port or 0 touches nothing.
 * @pre none (null ports and an empty block touch nothing; a null or not-ready instance is the identity).
 * @post none here: omx_fx_face_run() checks `run-keeps-the-face`.
 * @thread audio
 */
static inline void omx_idelay_instance_run(OmxIdelayInstance *s, const float *in_l, const float *in_r, float *out_l, float *out_r,
                                         uint32_t n) {
  omx_fx_face_run(s ? &s->face : NULL, in_l, in_r, out_l, out_r, n);
}

#define OMX_CONTRACT_STAGE "idelay-instance/latency"
/** The frames of latency the instance introduces: none.
 * @param s The instance.
 * @return 0.
 * @pre none (a null or not-ready instance reads 0 too).
 * @post `latency-published-zero`: the answer is OMX_IDELAY_INSTANCE_LATENCY_FRAMES, 0: the delay is the effect.
 * @thread audio */
static inline uint32_t omx_idelay_instance_latency(const OmxIdelayInstance *s) {
  const uint32_t frames = omx_fx_face_latency(s ? &s->face : NULL);
  OMX_POST((float)frames == OMX_IDELAY_INSTANCE_LATENCY_FRAMES, "latency-published-zero");
  return frames;
}
#undef OMX_CONTRACT_STAGE

#endif /* OMX_DSP_FX_IDELAY_INSTANCE_H */
