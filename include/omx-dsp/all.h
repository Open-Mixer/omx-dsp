// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file all.h
 * @brief libomxdsp: the umbrella header, the version and the state-layout export.
 *
 * Every primitive is a `static inline` function over caller-owned state in its own header;
 * this header includes them all.
 */
#ifndef OMX_DSP_ALL_H
#define OMX_DSP_ALL_H

#include <stddef.h>
#include <stdint.h>

/** @brief API major version: a symbol's meaning changes only with a bump here. */
#define OMXDSP_VERSION_MAJOR 0
/** @brief API minor version: additions only. */
#define OMXDSP_VERSION_MINOR 38
/** @brief Patch version: no API change. */
#define OMXDSP_VERSION_PATCH 1

/**
 * @brief The library version as one word, `major << 16 | minor << 8 | patch`.
 * @return The packed version of the headers this translation unit compiled against.
 * @note Thread-safe: a constant.
 * @thread audio
 */
static inline uint32_t omxdsp_version(void) {
  return ((uint32_t)OMXDSP_VERSION_MAJOR << 16) | ((uint32_t)OMXDSP_VERSION_MINOR << 8) |
         (uint32_t)OMXDSP_VERSION_PATCH;
}

#include <omx-dsp/laws.h>

/**
 * @brief Export a stateful primitive's state size and alignment so a host lays it out itself.
 *
 * Expands to `omx_<word>_state_size()` and `omx_<word>_state_align()`, both `static inline`,
 * returning `sizeof` and `OMXDSP_ALIGNOF` of `type`. A state so exported holds no pointer to itself.
 */
#define OMXDSP_STATE_LAYOUT(word, type)                                            \
  static inline size_t omx_##word##_state_size(void) { return sizeof(type); }     \
  static inline size_t omx_##word##_state_align(void) { return OMXDSP_ALIGNOF(type); }

#include <omx-dsp/align.h>
#include <omx-dsp/allpass.h>
#include <omx-dsp/balance_law.h>
#include <omx-dsp/biquad.h>
#include <omx-dsp/clipper.h>
#include <omx-dsp/laws.h>
#include <omx-dsp/definitions.h>
#include <omx-dsp/denormal.h>
#include <omx-dsp/divider.h>
#include <omx-dsp/envelope.h>
#include <omx-dsp/eq_defaults.h>
#include <omx-dsp/eq_design.h>
#include <omx-dsp/fader_law.h>
#include <omx-dsp/fdelay.h>
#include <omx-dsp/fft.h>
#include <omx-dsp/gaincomp.h>
#include <omx-dsp/gen.h>
#include <omx-dsp/kernel_desc.h>
#include <omx-dsp/lfo.h>
#include <omx-dsp/lookahead.h>
#include <omx-dsp/magnitude.h>
#include <omx-dsp/matched_pair.h>
#include <omx-dsp/mixmatrix.h>
#include <omx-dsp/note_map.h>
#include <omx-dsp/onepole.h>
#include <omx-dsp/ramp.h>
#include <omx-dsp/oversampler.h>
#include <omx-dsp/param.h>
#include <omx-dsp/port_int.h>
#include <omx-dsp/sample.h>
#include <omx-dsp/src.h>
#include <omx-dsp/tilt.h>
#include <omx-dsp/trim.h>
#include <omx-dsp/truepeak.h>
#include <omx-dsp/units.h>
#include <omx-dsp/wetdry.h>
#include <omx-dsp/width.h>
#include <omx-dsp/xover.h>

#endif /* OMX_DSP_ALL_H */
