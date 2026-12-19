/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
 *
 * align_instance.h — the console's input alignment delay: one microphone pushed back to meet another, an order-5 fractional line as a plugin instance: the shell's core, with no format in it.
 *
 * The core is `align.h`'s kernel, THE SAME one the console runs, served through the generic face
 * (face.h, docs/generic-face.md): this file adds no sample arithmetic. What it adds is what a host's
 * port model needs: the kernel's one control as a `resolve` argument, an in-to-out `run`, and the
 * latency, published.
 *
 * ## The control
 *
 * `input_align_delay`, the align kernel's one control `inputAlignDelay` (0 to 100 ms), in ms: clamped into its declared travel, a
 * non-finite word reading as its declared come-up value, no delay. Whole-sample delays are exact copies; between samples the line is a Lagrange-5 fraction at 88.2 kHz and above, the nearest whole sample below it (omx_align_target()), and a move slews, never clicks.
 *
 * LATENCY IS ZERO, AND PUBLISHED: the delay IS the effect, and a host that compensated it would undo
 * it. Bypass is the identity; re-engaging from bypass clears the line, so a re-engaged delay is a fresh
 * one. No allocation, no lock; every word of state, rings included, is in the caller's
 * {@link OmxAlignInstance}.
 */
/**
 * @file align_instance.h
 * @brief the console's input alignment delay: one microphone pushed back to meet another, an order-5 fractional line as a plugin instance: the shell's core, with no format in it.
 */
#ifndef OMX_DSP_FX_ALIGN_INSTANCE_H
#define OMX_DSP_FX_ALIGN_INSTANCE_H

#include <stdint.h>

#include <omx-dsp/align.h>
#include <omx-dsp/definitions.h>
#include <omx-dsp/fx/face.h>

/** @brief Audio legs in and out: TWO, a stereo pair. */
#define OMX_ALIGN_INSTANCE_CHANNELS 2
/** @brief The latency the instance reports to its host, frames: none. */
#define OMX_ALIGN_INSTANCE_LATENCY_FRAMES 0.0f

/** @brief The port default: the declared travel's floor, no delay. */
#define OMX_ALIGN_INSTANCE_INPUT_ALIGN_DELAY_DEFAULT ((float)OMX_INPUT_ALIGN_DELAY_RANGE_MIN)

/** @brief One instance: the generic face and the kernel state it serves, rings inline. Bound where it
 * lives: the face points into this struct, so it is never copied after init. */
typedef struct {
  /** The generic face over the kernel. */
  struct omx_fx_face face;
  /** The kernel's state, its rings included. */
  struct omx_align_kernel kernel;
} OmxAlignInstance;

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
static inline int omx_align_instance_init(OmxAlignInstance *s, float sr) {
  if (!s) return 0;
  return omx_fx_face_init(&s->face, omx_align_desc(), &s->kernel, sr);
}

/**
 * Resolve the host's control value for one cycle. `bypass` non-zero makes run() the identity.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity.
 * @param input_align_delay inputAlignDelay, 0 to 100 ms ms: The input alignment delay: how far one microphone is pushed back to meet another on the same source, 0 to 100 ms in steps of 0.0001 ms; 0 is the input, bit for bit.
 * @pre none (a null or not-ready instance is left as it is; any word, a non-finite one too, resolves inside the travel).
 * @post none here: omx_fx_face_resolve() checks `bypass-as-asked`.
 * @thread audio
 */
static inline void omx_align_instance_resolve(OmxAlignInstance *s, int bypass, float input_align_delay) {
  if (!s) return;
  omx_fx_face_resolve(&s->face, bypass, &input_align_delay);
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
static inline void omx_align_instance_run(OmxAlignInstance *s, const float *in_l, const float *in_r, float *out_l, float *out_r,
                                         uint32_t n) {
  omx_fx_face_run(s ? &s->face : NULL, in_l, in_r, out_l, out_r, n);
}

#define OMX_CONTRACT_STAGE "align-instance/latency"
/** The frames of latency the instance introduces: none.
 * @param s The instance.
 * @return 0.
 * @pre none (a null or not-ready instance reads 0 too).
 * @post `latency-published-zero`: the answer is OMX_ALIGN_INSTANCE_LATENCY_FRAMES, 0: the delay is the effect.
 * @thread audio */
static inline uint32_t omx_align_instance_latency(const OmxAlignInstance *s) {
  const uint32_t frames = omx_fx_face_latency(s ? &s->face : NULL);
  OMX_POST((float)frames == OMX_ALIGN_INSTANCE_LATENCY_FRAMES, "latency-published-zero");
  return frames;
}
#undef OMX_CONTRACT_STAGE

#endif /* OMX_DSP_FX_ALIGN_INSTANCE_H */
