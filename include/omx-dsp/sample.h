// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file sample.h
 * @brief The sample law: a word from outside that no sound can be counts as silence.
 *
 * A host, a graph client or a plugin upstream can hand over any float word (docs/threat-model.md). A
 * filter, a delay line or a level follower that takes in a NaN, an infinity or a number whose square
 * overflows keeps it for ever. So the word is replaced by 0 before a state sees it, and every other
 * word is handed on bit for bit.
 */
#ifndef OMX_DSP_SAMPLE_H
#define OMX_DSP_SAMPLE_H

#include <math.h>
#include <stdint.h>

#include <omx-dsp/laws.h>

/** @brief The largest magnitude that counts as sound: 2^20, 120 dB above full scale. Ninety-six inputs at
 * +24 dBFS, each with 10 dB more, sum to 74 dB; thirty-two equaliser bands at +18 dB lift a word of this
 * size to 6.6e34, still a float. */
#define OMX_SAMPLE_MAX 1048576.0f

#undef OMX_CONTRACT_STAGE
#define OMX_CONTRACT_STAGE "sample/clean"
/**
 * @brief A word from outside as a sample: the word itself, or 0 when it is not a number, infinite or beyond
 *        OMX_SAMPLE_MAX.
 * @param x Any float word.
 * @return `x`, bit for bit, when |x| <= OMX_SAMPLE_MAX, else 0.
 * @pre none (every word has its answer).
 * @post `a-sample`: the answer is finite and within OMX_SAMPLE_MAX.
 * @note Thread-safe: one compare, no call.
 * @thread audio
 */
static inline float omx_sample_clean(float x) {
  const float y = fabsf(x) <= OMX_SAMPLE_MAX ? x : 0.0f; /* false for a NaN */
  OMX_POST(y >= -OMX_SAMPLE_MAX && y <= OMX_SAMPLE_MAX, "a-sample");
  return y;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "sample/clean-block"
/**
 * @brief omx_sample_clean() over a block, in place.
 * @param b The block, `n` samples of any words.
 * @param n The block length, samples; 0 touches nothing.
 * @pre `block-given`: `b` is not NULL, unless `n` is 0.
 * @post `every-word-a-sample`: each word is finite and within OMX_SAMPLE_MAX.
 * @note Thread-safe on distinct blocks: no allocation, no lock, no I/O.
 * @thread audio
 */
static inline void omx_sample_clean_block(float *b, uint32_t n) {
  OMX_PRE(b || n == 0u, "block-given");
  for (uint32_t i = 0u; i < n; i++) b[i] = omx_sample_clean(b[i]);
  OMX_POST(omx_block_finite(b, n) && omx_block_absmax(b, n) <= OMX_SAMPLE_MAX, "every-word-a-sample");
}
#undef OMX_CONTRACT_STAGE

#endif /* OMX_DSP_SAMPLE_H */
