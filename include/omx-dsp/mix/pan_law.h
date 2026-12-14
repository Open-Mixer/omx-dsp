// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file omx_pan_law.h
 * @brief The pan law for a MONO source, driven by a speaker layout: pairwise constant power, the
 *        source's position mapped onto the adjacent pair of speakers and split between them by
 *        cosine and sine.
 *
 * Stereo and LCR are two layouts of this one law on an AXIS. 5.1 and 7.1 are the same law on a RING
 * (surround mains): the speakers listed by azimuth,
 * the source placed by a 2-D position (an azimuth and a spread), the pair around the ring split by
 * the same cosine and sine (omx_pan_split(), the one kernel both walks call), an LFE send that is
 * one more coefficient and not geometry, and the ITU-R BS.775 downmix to Lo/Ro/M as more entries
 * in G (omx_pan_downmix()).
 *
 * An axis layout is the speakers on the pan axis, each at its pan
 * position (its angle mapped onto [-1, +1], first at -1, last at +1), plus an optional discrete
 * centre speaker that takes a share of the source near the middle (the centre window) scaled down
 * by the divergence; whatever power the centre does not take goes pairwise over the axis. The
 * gains, one per speaker, go straight into G (omx_mixmatrix.h).
 *
 * For the stereo layout this is the engine's `omx_pan_law` (OpenMixer's
 * mix_dsp.h) bit for bit: theta = (pan + 1)·π/4, left cos, right sin.
 * For the LCR layout it is the engine's `omx_lcr_pan` (mix_lcr.h) bit for bit. A stereo SOURCE is
 * not panned but balanced: omx_balance_law.h.
 *
 * Stateless, pure, header-only. Not in omxdsp.h: include <omx-dsp/mix/pan_law.h>.
 */
#ifndef OMX_DSP_MIX_PAN_LAW_H
#define OMX_DSP_MIX_PAN_LAW_H

#include <math.h>
#include <stdint.h>

#include <omx-dsp/balance_law.h>
#include <omx-dsp/laws.h>

/** @brief The most speakers a layout puts on the pan axis. */
#define OMX_PAN_AXIS_MAX 8u

/** @brief The most gains one layout produces: the axis speakers and a discrete centre. */
#define OMX_PAN_SPEAKERS_MAX (OMX_PAN_AXIS_MAX + 1u)

/** @brief A quarter turn, float: the angle one pair of adjacent speakers spans. */
#define OMX_PAN_HALF_PI 1.57079632679489661923f

/**
 * @brief The LCR downmix's centre level, linear: an LCR bus's discrete centre folds onto a stereo
 *        pair as `Lo = L + clev·C`, `Ro = R + clev·C`, at −3.01 dB.
 *
 * The float nearest 1/√2 (0.70710677), the standard downmix default for the centre (`clev`), the
 * same value as the surround level (`slev`). Applied where an LCR bus feeds a stereo destination
 * (a monitor, the cue crossfade); never a per-leg coefficient of its own.
 */
#define OMX_PAN_LCR_FOLD_CLEV 0.70710678f

/**
 * @brief The 5.1 layout's azimuths in degrees, in SMPTE slot order L R C LFE Ls Rs (ITU-R BS.775:
 *        fronts at ±30°, surrounds at ±110°). Negative is left, 0 is front; the LFE slot's 0 is
 *        never read (the LFE is a send, not geometry).
 */
#define OMX_PAN_AZIMUTH_5_1_INIT {-30.0f, 30.0f, 0.0f, 0.0f, -110.0f, 110.0f}

/**
 * @brief The 7.1 layout's azimuths in degrees, in SMPTE slot order L R C LFE Ls Rs Lrs Rrs (ITU-R
 *        BS.2051 System I, ruled Q5 2026-11-30: sides at ±90°, rears at ±150°).
 */
#define OMX_PAN_AZIMUTH_7_1_INIT {-30.0f, 30.0f, 0.0f, 0.0f, -90.0f, 90.0f, -150.0f, 150.0f}

/** @brief The LFE's slot in the SMPTE order (L R C LFE …), the console's `role_slot` of `LFE`. */
#define OMX_PAN_LFE_SLOT 3

/**
 * @brief A speaker at or inside this azimuth (degrees, either side) is a FRONT speaker to the
 *        downmix (coefficient 1 into its own side); past it, a SURROUND (coefficient `slev`).
 *        Fronts sit at ±30°, the nearest surrounds at ±90° (7.1) or ±110° (5.1).
 */
#define OMX_PAN_DOWNMIX_FRONT_MAX_DEG 60.0f

/** @brief The surround downmix levels the owner allows (Q3, 2026-11-30): −3, −4.5 or −6 dB. */
enum omx_pan_slev {
  OMX_PAN_SLEV_M3DB = 0,   /**< 1/√2, −3.01 dB: the BS.775 default (the same float as clev). */
  OMX_PAN_SLEV_M4_5DB = 1, /**< 10^(−4.5/20), −4.50 dB. */
  OMX_PAN_SLEV_M6DB = 2,   /**< 1/2, −6.02 dB. */
  OMX_PAN_SLEV_COUNT = 3
};

/** @brief The linear `slev` of each omx_pan_slev, in that order. */
#define OMX_PAN_SLEV_INIT {0.70710678f, 0.59566214f, 0.5f}

/**
 * @brief A speaker layout for the pan law: an AXIS (stereo, LCR) or a RING (5.1, 7.1).
 *
 * Gains are numbered by slot. On an axis layout (`n_ring == 0`): axis speakers first, left to
 * right (`0 .. n_axis-1`), then the discrete centre when the layout has one (`n_axis`). Stereo is
 * {L, R}; LCR is {L, R, C}, which is the engine's leg order (L = 0, R = 1, C = 2). On a ring
 * layout (`n_ring > 0`, `n_axis == 0`) the slots are the SMPTE order L R C LFE Ls Rs Lrs Rrs, the
 * console's `role_slot`, so every existing slot keeps its index. Every layout carries each slot's
 * azimuth: the ring law reads it, and the downmix (omx_pan_downmix()) derives each slot's
 * coefficients from it. The `n_ring`, `lfe` and `ring` fields are read only when `n_ring > 0`, so
 * an axis layout zero-initialised by hand stays an axis layout.
 */
struct omx_pan_layout {
  uint32_t n_axis;               /**< Speakers on the pan axis, 2 .. OMX_PAN_AXIS_MAX; 0 on a ring. */
  float pos[OMX_PAN_AXIS_MAX];   /**< Their pan positions, strictly ascending, -1 first, +1 last. */
  int centre;                    /**< Non-zero: a discrete centre speaker follows the axis. */
  float centre_half_width;       /**< The centre window's half width in pan units, > 0. */
  float azimuth[OMX_PAN_SPEAKERS_MAX]; /**< Each slot's azimuth in degrees, (−180, 180], 0 front,
                                            negative left. Stereo L −30, R +30; LCR adds C 0. */
  uint32_t n_ring;               /**< 0: an axis layout. Else the ring's main speakers (no LFE),
                                      2 .. OMX_PAN_AXIS_MAX. */
  int lfe;                       /**< On a ring: the LFE's slot, or −1 for none. */
  uint8_t ring[OMX_PAN_AXIS_MAX]; /**< On a ring: its main slots by ascending azimuth, derived
                                       by omx_pan_layout_ring() from `azimuth`. */
};

/**
 * @brief The stereo layout: two speakers, at -1 and +1, no discrete centre.
 * @param l Out: the layout.
 * @note Stores only. Thread-safe: writes only `*l`.
 * @thread audio
 */
static inline void omx_pan_layout_stereo(struct omx_pan_layout *l) {
  l->n_axis = 2u;
  for (uint32_t i = 0; i < OMX_PAN_AXIS_MAX; i++) l->pos[i] = 0.0f;
  l->pos[0] = -1.0f;
  l->pos[1] = 1.0f;
  l->centre = 0;
  l->centre_half_width = 1.0f;
  for (uint32_t i = 0; i < OMX_PAN_SPEAKERS_MAX; i++) l->azimuth[i] = 0.0f;
  l->azimuth[0] = -30.0f;
  l->azimuth[1] = 30.0f;
  l->n_ring = 0u;
  l->lfe = -1;
  for (uint32_t i = 0; i < OMX_PAN_AXIS_MAX; i++) l->ring[i] = 0u;
}

/**
 * @brief The LCR layout: the stereo pair on the axis and a discrete centre speaker.
 * @param l Out: the layout.
 * @param centre_half_width The centre window's half width in pan units: the centre's share is 1
 *        at pan 0 and falls linearly to 0 at |pan| = this (the console's
 *        OMX_CENTRE_WINDOW_HALF_WIDTH).
 * @note Stores only. Thread-safe: writes only `*l`.
 * @thread audio
 */
static inline void omx_pan_layout_lcr(struct omx_pan_layout *l, float centre_half_width) {
  omx_pan_layout_stereo(l);
  l->centre = 1;
  l->centre_half_width = centre_half_width;
  l->azimuth[2] = 0.0f;
}

#undef OMX_CONTRACT_STAGE
#define OMX_CONTRACT_STAGE "mix/pan-layout-ring"
/**
 * @brief A ring layout: `n_slots` slots, each at its azimuth, one of them (or none) the LFE.
 *
 * The main slots (every slot but the LFE) are sorted by azimuth into `ring`, the order the law
 * walks around the circle. Refuses, writing nothing past the axis fields' reset, a slot count out
 * of range, an LFE slot outside the slots, a main speaker count under 2 or over
 * OMX_PAN_AXIS_MAX, an azimuth that is not finite or outside (−180, 180], or two main speakers
 * at one azimuth (the pair between them would span nothing).
 * @param l Out: the layout.
 * @param n_slots The slots, the LFE included, at most OMX_PAN_SPEAKERS_MAX.
 * @param azimuth_deg `n_slots` azimuths in degrees; the LFE slot's is not read.
 * @param lfe_slot The LFE's slot, or −1 for none.
 * @return 0, or −1 refused (then `l->n_ring` is 0 and the law's preconditions refuse it).
 * @post `ring-ascending`: on 0, `ring` lists the main slots by strictly ascending azimuth.
 * @note An insertion sort of at most OMX_PAN_AXIS_MAX slots. Thread-safe: writes only `*l`.
 * @thread control
 */
static inline int omx_pan_layout_ring(struct omx_pan_layout *l, uint32_t n_slots,
                                      const float *azimuth_deg, int lfe_slot) {
  omx_pan_layout_stereo(l);
  l->n_axis = 0u;
  for (uint32_t i = 0; i < OMX_PAN_SPEAKERS_MAX; i++) l->azimuth[i] = 0.0f;
  if (n_slots > OMX_PAN_SPEAKERS_MAX) return -1;
  if (lfe_slot < -1 || lfe_slot >= (int)n_slots) return -1;
  const uint32_t n_main = n_slots - (lfe_slot >= 0 ? 1u : 0u);
  if (n_main < 2u || n_main > OMX_PAN_AXIS_MAX) return -1;
  uint32_t k = 0;
  for (uint32_t i = 0; i < n_slots; i++) {
    if ((int)i == lfe_slot) continue;
    const float a = azimuth_deg[i];
    if (!(a > -180.0f && a <= 180.0f)) return -1;
    uint32_t j = k;
    while (j > 0 && azimuth_deg[l->ring[j - 1u]] > a) {
      l->ring[j] = l->ring[j - 1u];
      j--;
    }
    if (j > 0 && azimuth_deg[l->ring[j - 1u]] == a) return -1;
    l->ring[j] = (uint8_t)i;
    k++;
  }
  for (uint32_t i = 0; i < n_slots; i++) l->azimuth[i] = (int)i == lfe_slot ? 0.0f : azimuth_deg[i];
  l->lfe = lfe_slot;
  l->n_ring = n_main;
#ifdef OMX_CONTRACTS
  int asc = 1;
  for (uint32_t i = 1; i < n_main; i++) asc &= l->azimuth[l->ring[i - 1u]] < l->azimuth[l->ring[i]];
  OMX_POST(asc, "ring-ascending");
#endif
  return 0;
}
#undef OMX_CONTRACT_STAGE

/**
 * @brief The 5.1 layout (ITU-R BS.775): L −30°, R +30°, C 0°, LFE, Ls −110°, Rs +110°.
 * @param l Out: the layout, slots L R C LFE Ls Rs.
 * @note omx_pan_layout_ring() over OMX_PAN_AZIMUTH_5_1_INIT. Thread-safe: writes only `*l`.
 * @thread control
 */
static inline void omx_pan_layout_5_1(struct omx_pan_layout *l) {
  static const float az[6] = OMX_PAN_AZIMUTH_5_1_INIT;
  (void)omx_pan_layout_ring(l, 6u, az, OMX_PAN_LFE_SLOT);
}

/**
 * @brief The 7.1 layout (ITU-R BS.2051 System I): L −30°, R +30°, C 0°, LFE, Ls −90°, Rs +90°,
 *        Lrs −150°, Rrs +150°.
 * @param l Out: the layout, slots L R C LFE Ls Rs Lrs Rrs.
 * @note omx_pan_layout_ring() over OMX_PAN_AZIMUTH_7_1_INIT. Thread-safe: writes only `*l`.
 * @thread control
 */
static inline void omx_pan_layout_7_1(struct omx_pan_layout *l) {
  static const float az[8] = OMX_PAN_AZIMUTH_7_1_INIT;
  (void)omx_pan_layout_ring(l, 8u, az, OMX_PAN_LFE_SLOT);
}

/**
 * @brief The number of gains a layout produces: its axis speakers, plus one for a centre; on a
 *        ring, its main speakers plus one for an LFE.
 * @param l The layout.
 * @return `n_axis` (+1 with a discrete centre), or `n_ring` (+1 with an LFE).
 * @note Two compares. Thread-safe: pure.
 * @thread audio
 */
static inline uint32_t omx_pan_layout_speakers(const struct omx_pan_layout *l) {
  if (l->n_ring) return l->n_ring + (l->lfe >= 0 ? 1u : 0u);
  return l->n_axis + (l->centre ? 1u : 0u);
}

/**
 * @brief The discrete centre's window: 1 at pan 0, falling linearly to 0 at |pan| = `half_width`.
 *
 * The engine's `omx_lcr_centre_window`. It reads the pan as given, not clamped (past ±1 the
 * window is already 0 for any half width up to 1).
 * @param pan The pan position.
 * @param half_width The window's half width in pan units, > 0.
 * @return The window, in [0, 1].
 * @note A divide and two compares. Thread-safe: pure.
 * @thread audio
 */
static inline float omx_pan_centre_window(float pan, float half_width) {
  float w = 1.0f - fabsf(pan) / half_width;
  if (w < 0.0f) w = 0.0f;
  if (w > 1.0f) w = 1.0f;
  return w;
}

/**
 * @brief The pair split, the one kernel of the law: a source `t` into a pair of adjacent speakers
 *        that span `span`, theta = t·(π/2 / span), the near speaker cos(theta), the far sin(theta).
 *
 * The axis walk (omx_pan_pair(), `t` and `span` in pan units) and the ring walk (omx_pan_ring(),
 * in degrees) both call it, so the surround law is this law and not a second one.
 * @param t The source's distance from the near speaker, 0 .. span.
 * @param span The pair's span, > 0.
 * @param g_near Out: cos(theta).
 * @param g_far Out: sin(theta).
 * @note One divide, one multiply, one cosf, one sinf. Thread-safe: pure.
 * @thread audio
 */
static inline void omx_pan_split(float t, float span, float *g_near, float *g_far) {
  const float theta = t * (OMX_PAN_HALF_PI / span);
  *g_near = cosf(theta);
  *g_far = sinf(theta);
}

#undef OMX_CONTRACT_STAGE
#define OMX_CONTRACT_STAGE "mix/pan-pair"
/**
 * @brief Pairwise constant power over the layout's axis: one gain per axis speaker.
 *
 * The pan, clamped to [-1, +1], falls between two adjacent axis speakers k and k+1;
 * omx_pan_split(pan − pos[k], pos[k+1] − pos[k]) gives g[k] = cos(theta), g[k+1] = sin(theta),
 * every other axis gain 0. For two speakers at ±1 the scale is exactly π/4 in float, so this is
 * the engine's (pan + 1)·π/4 bit for bit.
 * @param l The layout.
 * @param pan The pan position; clamped by omx_clamp_pan().
 * @param g Out: `l->n_axis` gains.
 * @pre `layout-axis-in-range`: 2 <= n_axis <= OMX_PAN_AXIS_MAX.
 * @post `legs-not-inverted`: no gain below -1e-6 (at the pair's far end cosf(π/2) is -4.4e-8, a
 *       rounding of zero); `constant-power`: the gains' squares sum to 1 within 1e-5.
 * @note One cosf, one sinf, a walk of at most OMX_PAN_AXIS_MAX positions. Thread-safe: pure.
 * @thread audio
 */
static inline void omx_pan_pair(const struct omx_pan_layout *l, float pan, float *g) {
  OMX_PRE(l->n_axis >= 2u && l->n_axis <= OMX_PAN_AXIS_MAX, "layout-axis-in-range");
  const float p = omx_clamp_pan(pan);
  uint32_t k = 0;
  while (k + 2u < l->n_axis && p > l->pos[k + 1u]) k++;
  for (uint32_t i = 0; i < l->n_axis; i++) g[i] = 0.0f;
  omx_pan_split(p - l->pos[k], l->pos[k + 1u] - l->pos[k], &g[k], &g[k + 1u]);
  OMX_POST(g[k] >= -1e-6f && g[k + 1u] >= -1e-6f, "legs-not-inverted");
  OMX_POST(fabsf(g[k] * g[k] + g[k + 1u] * g[k + 1u] - 1.0f) < 1e-5f, "constant-power");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "mix/pan-gains"
/**
 * @brief The pan law over a layout: one gain per speaker for a mono source at `pan`.
 *
 * Without a centre this is omx_pan_pair(). With one, the centre takes
 * cW = (1 − divergence)·window(pan), and the axis gains are scaled by sqrt(1 − cW²), so the power
 * still sums to 1: divergence 1 is the plain pairwise law, divergence 0 a hard discrete centre at
 * pan 0. This is the engine's `omx_lcr_pan` bit for bit.
 * @param l The layout.
 * @param pan The pan position; the pair clamps it, the centre window reads it as given.
 * @param divergence The centre's divergence, clamped to [0, 1]; ignored without a centre.
 * @param g Out: omx_pan_layout_speakers(l) gains.
 * @pre `layout-axis-in-range` (omx_pan_pair()).
 * @post `constant-power`: the gains' squares sum to 1 within 1e-4.
 * @note One cosf, one sinf, one sqrtf. Thread-safe: pure.
 * @thread audio
 */
static inline void omx_pan_gains(const struct omx_pan_layout *l, float pan, float divergence,
                                 float *g) {
  omx_pan_pair(l, pan, g);
  if (!l->centre) return;
  float div = divergence;
  if (div < 0.0f) div = 0.0f;
  if (div > 1.0f) div = 1.0f;
  const float cW = (1.0f - div) * omx_pan_centre_window(pan, l->centre_half_width);
  float phantom_sq = 1.0f - cW * cW;
  if (phantom_sq < 0.0f) phantom_sq = 0.0f;
  const float phantom = sqrtf(phantom_sq);
  for (uint32_t i = 0; i < l->n_axis; i++) g[i] = g[i] * phantom;
  g[l->n_axis] = cW;
#ifdef OMX_CONTRACTS
  double power = 0.0;
  for (uint32_t i = 0; i <= l->n_axis; i++) power += (double)g[i] * g[i];
  OMX_POST(fabs(power - 1.0) < 1e-4, "constant-power");
#endif
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "mix/pan-ring"
/**
 * @brief The law on a ring: one gain per slot for a mono source at an azimuth, with a spread.
 *
 * The azimuth (degrees, wrapped onto the circle) falls between two main speakers adjacent around
 * the ring, the pair across ±180° included, and omx_pan_split() splits it between them. The
 * spread then blends that pair toward equal power over every main speaker,
 * a = (1 − spread)·pair + spread/√n, and renormalises so the power of the gains sums to 1:
 * spread 0 is the pair alone (at a speaker's own azimuth, that speaker at exactly 1), spread 1
 * is 1/n of the power in each. The centre takes part like any other speaker. The LFE slot is 0:
 * the LFE is a send (omx_pan_surround_gains()), not geometry.
 * @param l A ring layout (omx_pan_layout_ring()).
 * @param azimuth_deg The source's azimuth in degrees, wrapped onto the circle; not finite reads as 0.
 * @param spread The spread, clamped to [0, 1]; NaN reads as 0.
 * @param g Out: omx_pan_layout_speakers(l) gains, in slot order.
 * @pre `layout-is-a-ring`: 2 <= n_ring <= OMX_PAN_AXIS_MAX.
 * @post `legs-not-inverted`: no gain below −1e-6; `constant-power`: the gains' squares sum to 1
 *       within 1e-6; `lfe-is-not-geometry`: the LFE slot is 0.
 * @note One cosf, one sinf, one sqrtf, a walk of at most OMX_PAN_AXIS_MAX speakers. Thread-safe: pure.
 * @thread audio
 */
static inline void omx_pan_ring(const struct omx_pan_layout *l, float azimuth_deg, float spread,
                                float *g) {
  OMX_PRE(l->n_ring >= 2u && l->n_ring <= OMX_PAN_AXIS_MAX, "layout-is-a-ring");
  const uint32_t n = l->n_ring, ns = omx_pan_layout_speakers(l);
  float a = azimuth_deg - azimuth_deg == 0.0f ? azimuth_deg : 0.0f;
  a -= 360.0f * floorf((a + 180.0f) * (1.0f / 360.0f)); /* [-180, 180) */
  float s = spread == spread ? spread : 0.0f;
  if (s < 0.0f) s = 0.0f;
  if (s > 1.0f) s = 1.0f;
  for (uint32_t i = 0; i < ns; i++) g[i] = 0.0f;
  /* the pair: the last speaker at or before a, and the next around the ring */
  const float first = l->azimuth[l->ring[0]], last = l->azimuth[l->ring[n - 1u]];
  uint32_t near, far;
  float t, span;
  if (a < first || a >= last) {
    near = l->ring[n - 1u];
    far = l->ring[0];
    span = first + 360.0f - last;
    t = a >= last ? a - last : a + 360.0f - last;
  } else {
    uint32_t k = 0;
    while (k + 2u < n && a >= l->azimuth[l->ring[k + 1u]]) k++;
    near = l->ring[k];
    far = l->ring[k + 1u];
    span = l->azimuth[far] - l->azimuth[near];
    t = a - l->azimuth[near];
  }
  omx_pan_split(t, span, &g[near], &g[far]);
  /* the spread: toward equal power over the main speakers, then back to unit power */
  const float even = s / sqrtf((float)n);
  double power = 0.0;
  for (uint32_t i = 0; i < n; i++) {
    float *gi = &g[l->ring[i]];
    *gi = (1.0f - s) * *gi + even;
    power += (double)*gi * *gi;
  }
  const float norm = (float)(1.0 / sqrt(power));
  for (uint32_t i = 0; i < n; i++) g[l->ring[i]] *= norm;
#ifdef OMX_CONTRACTS
  double p2 = 0.0;
  int inverted = 0;
  for (uint32_t i = 0; i < ns; i++) {
    p2 += (double)g[i] * g[i];
    inverted |= g[i] < -1e-6f;
  }
  OMX_POST(!inverted, "legs-not-inverted");
  OMX_POST(fabs(p2 - 1.0) < 1e-6, "constant-power");
  OMX_POST(l->lfe < 0 || g[l->lfe] == 0.0f, "lfe-is-not-geometry");
#endif
}
#undef OMX_CONTRACT_STAGE

/**
 * @brief The 2-D pad's position as an azimuth and a spread (Q1, ruled 2026-11-30: the X/Y pad).
 *
 * azimuth = atan2(x, y), so the front of the pad is 0°, its right edge +90° and its rear ±180°;
 * r = min(1, hypot(x, y)) is a point source at the edge (r = 1) and an even spread at the centre
 * (r = 0); `divergence` widens it on top: spread = 1 − r·(1 − divergence).
 * @param x Left to right, clamped to [−1, 1]; NaN reads as 0.
 * @param y Rear to front, clamped to [−1, 1]; NaN reads as 0.
 * @param divergence Clamped to [0, 1]; NaN reads as 0.
 * @param azimuth_deg Out: the azimuth in degrees, [−180, 180].
 * @param spread Out: the spread, [0, 1].
 * @note One atan2 (double), one sqrtf. Thread-safe: pure.
 * @thread audio
 */
static inline void omx_pan_xy(float x, float y, float divergence, float *azimuth_deg,
                              float *spread) {
  const float cx = omx_clamp_pan(x), cy = omx_clamp_pan(y);
  float r = sqrtf(cx * cx + cy * cy); /* |cx|, |cy| <= 1: no overflow for hypot to guard */
  if (r > 1.0f) r = 1.0f;
  float d = divergence == divergence ? divergence : 0.0f;
  if (d < 0.0f) d = 0.0f;
  if (d > 1.0f) d = 1.0f;
  *azimuth_deg = (float)(atan2((double)cx, (double)cy) * 57.29577951308232);
  *spread = 1.0f - r * (1.0f - d);
}

#define OMX_CONTRACT_STAGE "mix/pan-surround"
/**
 * @brief The surround law for a mono source on the pad: the ring law at the pad's azimuth and
 *        spread, and the LFE send at the LFE slot.
 *
 * `lfe` is one more coefficient into G, independent of the position. It is taken
 * post-fader (Q2, ruled 2026-11-30): a strip multiplies every slot of this, the LFE included, by
 * its level (omx_mix_strip_surround_gains()), so the LFE follows the channel's fader into MAIN.
 * @param l A ring layout.
 * @param x The pad's x (omx_pan_xy()).
 * @param y The pad's y (omx_pan_xy()).
 * @param divergence The divergence (omx_pan_xy()).
 * @param lfe The LFE send, linear, ≥ 0 (a dB send through omx_db_to_lin()); ignored without an LFE.
 * @param g Out: omx_pan_layout_speakers(l) gains, in slot order.
 * @pre `layout-is-a-ring` (omx_pan_ring()); `lfe-is-a-gain`: `lfe` finite and ≥ 0.
 * @note omx_pan_xy() and omx_pan_ring(). Thread-safe: pure.
 * @thread audio
 */
static inline void omx_pan_surround_gains(const struct omx_pan_layout *l, float x, float y,
                                          float divergence, float lfe, float *g) {
  OMX_PRE(lfe - lfe == 0.0f && lfe >= 0.0f, "lfe-is-a-gain");
  float az, spread;
  omx_pan_xy(x, y, divergence, &az, &spread);
  omx_pan_ring(l, az, spread, g);
  if (l->lfe >= 0) g[l->lfe] = lfe;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "mix/pan-downmix"
/**
 * @brief The downmix of a layout to Lo, Ro and M as coefficients, one per slot: the entries of G
 *        that sum a bus's legs into its derived stereo and mono outputs (ITU-R BS.775).
 *
 * Each slot's coefficients come from its azimuth, never from a format name: a slot at 0° (the
 * centre) is `clev` into both Lo and Ro; a front (|azimuth| ≤ OMX_PAN_DOWNMIX_FRONT_MAX_DEG) is 1
 * into its own side; a surround is `slev` into its own side; the LFE is 0 everywhere (Q3: no LFE
 * re-inject). So Lo = L + clev·C + slev·(Ls + Lrs), Ro = R + clev·C + slev·(Rs + Rrs), and
 * M = g_mono·(Lo + Ro). `clev` is fixed at OMX_PAN_LCR_FOLD_CLEV (−3.01 dB); the LCR fold is
 * this table's three-slot case.
 * @param l The layout (an axis or a ring).
 * @param slev Which surround level (enum omx_pan_slev).
 * @param g_mono The mono fold's per-leg gain, linear, (0, 1] (the console's −6 or −3 dB).
 * @param lo Out: omx_pan_layout_speakers(l) coefficients into Lo.
 * @param ro Out: the same into Ro.
 * @param m Out: the same into M.
 * @return 0, or −1 refused (an `slev` not in the table, a `g_mono` out of range), writing nothing.
 * @post `lfe-excluded`: the LFE slot is 0 in Lo, Ro and M.
 * @note One pass over the slots. Thread-safe: pure.
 * @thread control
 */
static inline int omx_pan_downmix(const struct omx_pan_layout *l, uint32_t slev, float g_mono,
                                  float *lo, float *ro, float *m) {
  static const float SLEV[OMX_PAN_SLEV_COUNT] = OMX_PAN_SLEV_INIT;
  if (slev >= (uint32_t)OMX_PAN_SLEV_COUNT) return -1;
  if (!(g_mono > 0.0f && g_mono <= 1.0f)) return -1;
  const uint32_t ns = omx_pan_layout_speakers(l);
  const int lfe = l->n_ring ? l->lfe : -1;
  for (uint32_t i = 0; i < ns; i++) {
    const float a = l->azimuth[i];
    float cl = 0.0f, cr = 0.0f;
    if ((int)i == lfe) {
      /* no LFE re-inject */
    } else if (a == 0.0f) {
      cl = OMX_PAN_LCR_FOLD_CLEV;
      cr = OMX_PAN_LCR_FOLD_CLEV;
    } else {
      const float c = fabsf(a) <= OMX_PAN_DOWNMIX_FRONT_MAX_DEG ? 1.0f : SLEV[slev];
      if (a < 0.0f) cl = c;
      else cr = c;
    }
    lo[i] = cl;
    ro[i] = cr;
    m[i] = g_mono * (cl + cr);
  }
  OMX_POST(lfe < 0 || (lo[lfe] == 0.0f && ro[lfe] == 0.0f && m[lfe] == 0.0f), "lfe-excluded");
  return 0;
}
#undef OMX_CONTRACT_STAGE

/**
 * @brief The stereo pan law for a mono source: omx_pan_gains() over omx_pan_layout_stereo().
 *
 * pan -1 → (1, 0), 0 → (0.7071, 0.7071) (−3 dB per leg), +1 → (0, 1).
 * @param pan The pan position; clamped by omx_clamp_pan().
 * @param gL Out: the left gain.
 * @param gR Out: the right gain.
 * @note One cosf, one sinf. Thread-safe: pure.
 * @thread audio
 */
static inline void omx_pan_stereo(float pan, float *gL, float *gR) {
  struct omx_pan_layout l;
  omx_pan_layout_stereo(&l);
  float g[2];
  omx_pan_pair(&l, pan, g);
  *gL = g[0];
  *gR = g[1];
}

#endif /* OMX_DSP_MIX_PAN_LAW_H */
