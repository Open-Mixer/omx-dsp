// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file debleed_instance.h
 * @brief A bleed suppressor: what the other sources leak into a microphone, predicted per band from their own close
 *        microphones (the references) and taken out, causally, block by block.
 *
 * One instance per input channel. The target is one leg; up to OMX_DEBLEED_INSTANCE_REFS references come in beside
 * it (a host's auxiliary input). Per block of B frames (the `block` control, 128 or 256):
 *
 * - the target and each reference are analysed in a frame of 2B under a sqrt-Hann window, hop B: band powers
 *   `D(b)` and `X_k(b)` over ~27 bands (one below DEBLEED_LOW_EDGE_HZ, then DEBLEED_BANDS_PER_OCT to the octave);
 * - each reference has a reverberant tail, `T_k = max(X_k, a·T_k)`, falling 60 dB in roomTailS;
 * - the predicted bleed is `P(b) = Σ_k G_k(b)·X_k(b) + H_k(b)·T_k(b)`, with `G, H ≥ 0`;
 * - an own-source detector per band compares the smoothed target-to-references ratio with its tracked minimum (the
 *   bleed-only ratio, rising DEBLEED_FLOOR_RISE_DB_PER_S): within freezeDb of it the target's own source is quiet,
 *   and only then the model learns, a power-domain NLMS on `[G, H]` clamped at 0, step learnSpeed;
 * - each band's gain is an expander keyed by `r = D/P`: unity at `r ≥ protectDb`, depthDb at `r ≤ sensitivity`,
 *   dB-linear between, with an attack (DEBLEED_ATTACK_MS) and a release (DEBLEED_RELEASE_MS);
 * - the gained spectrum is resynthesised by sqrt-Hann weighted overlap-add.
 *
 * The gain never exceeds 1: the suppressor only attenuates. A reference not delivered is silence, which predicts no
 * bleed, so the target passes at unity. Until the model has learned anything the gain is unity. A waveform canceller
 * (multi-reference partitioned-block frequency-domain NLMS, MDF, with a foreground and background filter pair and a
 * per-band do-no-harm guard) can run ahead of the suppressor (`cancel`); it comes up off, because on a live stage the
 * bleed is not phase-coherent with any reference and it removes nothing there (measured on the Metropol show of
 * 2026-12-16), and it adds no latency.
 *
 * LATENCY IS 2B engaged (B to fill a block, B for the overlap), 0 bypassed: the house rule. A steady bypass is the input
 * bit for bit; the analysis keeps running through it, so the model is current when the suppressor comes back; each
 * change between the bodies is the house's one-block constant-gain crossfade (omx_wetdry_xfade_block's law), B frames
 * long, so a toggle has no step. A host reads the latency after every resolve; a change of `block` re-arms (the model
 * is forgotten). Nothing is allocated after init; every array is sized by the
 * declared maxima (REFS, BANDS_MAX, the 256-frame block, MDF_PARTITIONS).
 *
 * The time constants are declared in ms and seconds so the instance behaves the same at every rate; at 96 kHz and a
 * 256-frame block they are the reference implementation's per-hop poles exactly (debleed.py, the measured design).
 */
#ifndef OMX_DSP_FX_DEBLEED_INSTANCE_H
#define OMX_DSP_FX_DEBLEED_INSTANCE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/fft.h>
#include <omx-dsp/laws.h>
#include <omx-dsp/param.h>
#include <omx-dsp/definitions.h>
#include <omx-dsp/sample.h>

/** The references an instance reads at most: DEBLEED_REFS. */
#define OMX_DEBLEED_INSTANCE_REFS OMX_DEBLEED_REFS
/** The longest block, frames: the `block` choice's longer id. */
#define OMX_DEBLEED_INSTANCE_BLOCK_MAX 256u
/** The longest analysis frame, frames: twice the block. */
#define OMX_DEBLEED_INSTANCE_FRAME_MAX (2u * OMX_DEBLEED_INSTANCE_BLOCK_MAX)
/** The one-sided bins of the longest frame, DC to Nyquist. */
#define OMX_DEBLEED_INSTANCE_BINS_MAX (OMX_DEBLEED_INSTANCE_BLOCK_MAX + 1u)
/** The most bands: DEBLEED_BANDS_MAX. */
#define OMX_DEBLEED_INSTANCE_BANDS_MAX OMX_DEBLEED_BANDS_MAX
/** The leak model's features per band: each reference's band power and its tail. */
#define OMX_DEBLEED_INSTANCE_FEATURES (2u * OMX_DEBLEED_INSTANCE_REFS)
/** The waveform canceller's partitions: DEBLEED_MDF_PARTITIONS. */
#define OMX_DEBLEED_INSTANCE_MDF_PARTITIONS OMX_DEBLEED_MDF_PARTITIONS
/** The waveform canceller's detector bands: DEBLEED_MDF_BAND_EDGES_HZ's count. */
#define OMX_DEBLEED_INSTANCE_MDF_BANDS OMX_DEBLEED_MDF_BAND_EDGES_HZ_COUNT
/** The canceller's band edges, Hz: DEBLEED_MDF_BAND_EDGES_HZ; the top band runs to the Nyquist frequency. */
static const float OMX_DEBLEED_INSTANCE_MDF_EDGES[OMX_DEBLEED_MDF_BAND_EDGES_HZ_COUNT] = OMX_DEBLEED_MDF_BAND_EDGES_HZ_INIT;
/** The block of each `block` id, frames, in the ids' order. */
static const uint32_t OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[OMX_DEBLEED_BLOCKS_COUNT] = {128u, 256u};

/** The waveform canceller's state: the foreground and background filters and the reference spectra, each
 * partitions x references x bins, split into real and imaginary parts, the newest spectrum at `head`. */
typedef struct {
  float wf_re[OMX_DEBLEED_INSTANCE_MDF_PARTITIONS][OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BINS_MAX]; /**< foreground */
  float wf_im[OMX_DEBLEED_INSTANCE_MDF_PARTITIONS][OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BINS_MAX]; /**< its imaginary part */
  float wb_re[OMX_DEBLEED_INSTANCE_MDF_PARTITIONS][OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BINS_MAX]; /**< background */
  float wb_im[OMX_DEBLEED_INSTANCE_MDF_PARTITIONS][OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BINS_MAX]; /**< its imaginary part */
  float x_re[OMX_DEBLEED_INSTANCE_MDF_PARTITIONS][OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BINS_MAX];  /**< reference spectra */
  float x_im[OMX_DEBLEED_INSTANCE_MDF_PARTITIONS][OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BINS_MAX];  /**< their imaginary part */
  float xprev[OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BLOCK_MAX]; /**< each reference's previous block */
  float sxx[OMX_DEBLEED_INSTANCE_BINS_MAX];   /**< smoothed summed reference power per bin, the normaliser */
  float fmask[OMX_DEBLEED_INSTANCE_BINS_MAX]; /**< 1 below DEBLEED_MDF_FMAX_HZ, 0 above */
  uint8_t band[OMX_DEBLEED_INSTANCE_BINS_MAX]; /**< each bin's detector band */
  double erl[OMX_DEBLEED_INSTANCE_MDF_BANDS];  /**< the detector's tracked bleed-only ratio per band */
  double pds[OMX_DEBLEED_INSTANCE_MDF_BANDS];  /**< the detector's smoothed target power per band */
  double pxs[OMX_DEBLEED_INSTANCE_MDF_BANDS];  /**< the detector's smoothed reference power per band */
  double ein[OMX_DEBLEED_INSTANCE_MDF_BANDS];  /**< the do-no-harm guard's input energy per band */
  double eout[OMX_DEBLEED_INSTANCE_MDF_BANDS]; /**< the do-no-harm guard's output energy per band */
  double ef;       /**< the foreground's error energy */
  double eb;       /**< the background's error energy */
  uint32_t head;   /**< the newest partition's slot */
  uint32_t blk;    /**< blocks run since the canceller was armed */
  int fg_set;      /**< non-zero once the foreground took the background */
} OmxDebleedMdf;

/** One instance: the block's frames in and out, the analysis memories, the leak model, the detector, the gains, the
 * resolved controls and the canceller. */
typedef struct {
  float sr;          /**< The rate init bound the instance to, Hz. */
  uint32_t block;    /**< B, frames: the block the instance is armed at. */
  uint32_t frame;    /**< 2B, frames. */
  uint32_t bins;     /**< B + 1 one-sided bins. */
  uint32_t bands;    /**< The bands B and the rate make, at most BANDS_MAX. */
  uint32_t pos;      /**< Frames of the current block filled. */
  uint32_t blk;      /**< Blocks run since the model was last forgotten. */
  uint8_t band[OMX_DEBLEED_INSTANCE_BINS_MAX]; /**< each one-sided bin's band */
  float win[OMX_DEBLEED_INSTANCE_FRAME_MAX];   /**< the periodic sqrt-Hann window */
  float fin[OMX_DEBLEED_INSTANCE_BLOCK_MAX];   /**< the target's block being filled */
  float fref[OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BLOCK_MAX]; /**< the references' block being filled */
  float fout[OMX_DEBLEED_INSTANCE_BLOCK_MAX];  /**< the finished block being read out */
  float dprev[OMX_DEBLEED_INSTANCE_BLOCK_MAX]; /**< the target's previous block */
  float xprev[OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BLOCK_MAX]; /**< each reference's previous block */
  float ola[OMX_DEBLEED_INSTANCE_BLOCK_MAX];   /**< the overlap-add's second half */
  float dre[OMX_DEBLEED_INSTANCE_FRAME_MAX];    /**< the target's spectrum, real part */
  float dim[OMX_DEBLEED_INSTANCE_FRAME_MAX];    /**< the target's spectrum, imaginary part */
  float wre[OMX_DEBLEED_INSTANCE_FRAME_MAX];    /**< scratch, real part */
  float wim[OMX_DEBLEED_INSTANCE_FRAME_MAX];    /**< scratch, imaginary part */
  float dmdf[OMX_DEBLEED_INSTANCE_BLOCK_MAX];  /**< the canceller's output block */
  uint32_t fade;                               /**< frames of the body crossfade left, B down to 0 (0: steady) */
  uint8_t live[OMX_DEBLEED_INSTANCE_REFS];     /**< non-zero while a reference's frame holds a non-zero sample */
  double xb[OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BANDS_MAX];   /**< each reference's band power */
  double tail[OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BANDS_MAX]; /**< each reference's tail */
  double gw[OMX_DEBLEED_INSTANCE_FEATURES][OMX_DEBLEED_INSTANCE_BANDS_MAX]; /**< the model: G then H, per band */
  double fn[OMX_DEBLEED_INSTANCE_FEATURES][OMX_DEBLEED_INSTANCE_BANDS_MAX]; /**< the normaliser's running power */
  double erl[OMX_DEBLEED_INSTANCE_BANDS_MAX];  /**< the detector's tracked bleed-only ratio */
  double pds[OMX_DEBLEED_INSTANCE_BANDS_MAX];  /**< the detector's smoothed target power */
  double pxs[OMX_DEBLEED_INSTANCE_BANDS_MAX];  /**< the detector's smoothed reference power */
  double db[OMX_DEBLEED_INSTANCE_BANDS_MAX];   /**< the target's band power, last block */
  double pb[OMX_DEBLEED_INSTANCE_BANDS_MAX];   /**< the predicted bleed, last block */
  double g[OMX_DEBLEED_INSTANCE_BANDS_MAX];    /**< each band's gain now */
  uint8_t gate[OMX_DEBLEED_INSTANCE_BANDS_MAX]; /**< the detector's verdict, last block */
  double a_det;                                /**< the detector's per-hop pole */
  double a_att;                                /**< the gains' attack per-hop pole */
  double a_rel;                                /**< the gains' release per-hop pole */
  double a_norm;                               /**< the normaliser's per-hop pole */
  double a_sxx;                                /**< the canceller's spectrum per-hop pole */
  double a_energy;                             /**< the canceller's error-energy per-hop pole */
  double alpha;                                /**< the tails' per-hop power decay */
  double rise;                                 /**< the detector floor's per-hop rise, a power ratio */
  double floor;      /**< depthDb as a gain */
  double over;       /**< sensitivity, a power ratio */
  double r_open;     /**< protectDb as a power ratio */
  double mu;         /**< learnSpeed, 0 under hold */
  double freeze;     /**< freezeDb as a power ratio */
  double depth;      /**< the share of the cut applied, mixPct over 100 */
  float room_tail_s;   /**< roomTailS as resolve() clamped it */
  uint32_t block_id;   /**< the `block` id the instance is armed at */
  int hold;            /**< non-zero while `learn` is hold */
  int reset_was;       /**< the `reset` value the last resolve() saw, for its edge */
  int resetting;       /**< non-zero while `reset` is on: the model is held empty, nothing is learned */
  int cancel;          /**< non-zero while the canceller runs */
  int enabled;         /**< non-zero while engaged */
  int ready;           /**< non-zero once init bound the instance to a usable rate */
  float reduction_db;  /**< readout reductionDb */
  float bleed_db;      /**< readout bleedDb */
  float learning_bands; /**< readout learningBands */
  OmxDebleedMdf mdf;   /**< the waveform canceller */
} OmxDebleedInstance;

static inline void omx_debleed_instance_resolve(OmxDebleedInstance *s, int bypass, float depth_db, float sensitivity,
                                                float protect_db, float room_tail_s, float learn_speed, float freeze_db,
                                                int block, int learn, int reset, float mix_pct, int cancel);

#define OMX_CONTRACT_STAGE "debleed/instance-arm"
/** A per-hop pole from a time constant in ms.
 * @param tau_ms The time constant, ms.
 * @param hop The hop, frames.
 * @param sr The rate, Hz.
 * @return The pole, `exp(-hop / (sr·tau))`.
 * @pre `time-constant-positive`: tau_ms, hop and sr are positive and tau_ms and sr finite.
 * @post `pole-in-unit-interval`: the pole is in [0, 1), a decay.
 * @thread audio */
static inline double omx_debleed_pole(double tau_ms, uint32_t hop, float sr) {
  OMX_PRE(tau_ms > 0.0 && tau_ms - tau_ms == 0.0 && hop > 0u && sr > 0.0f && sr - sr == 0.0f, "time-constant-positive");
  const double p = exp(-(double)hop * 1000.0 / ((double)sr * tau_ms));
  OMX_POST(p >= 0.0 && p < 1.0, "pole-in-unit-interval");
  return p;
}

/** The bands of a frame at a rate: one below DEBLEED_LOW_EDGE_HZ, then DEBLEED_BANDS_PER_OCT to the octave, the top
 * one running to the Nyquist frequency; each one-sided bin's band written to `band`, the empty bands dropped.
 * @param band The bins' bands, `frame/2 + 1` written.
 * @param frame The frame, frames.
 * @param sr The rate, Hz.
 * @return The bands, at most OMX_DEBLEED_INSTANCE_BANDS_MAX.
 * @pre `frame-and-rate`: `band` is an array, the frame is even, 2 to OMX_DEBLEED_INSTANCE_FRAME_MAX frames, and the
 *      rate positive and finite.
 * @post `bands-cover-the-bins`: 1 to OMX_DEBLEED_INSTANCE_BANDS_MAX bands, the first bin in band 0, the last in the
 *       last band.
 * @thread audio */
static inline uint32_t omx_debleed_bands(uint8_t *band, uint32_t frame, float sr) {
  OMX_PRE(band != NULL && frame >= 2u && frame <= OMX_DEBLEED_INSTANCE_FRAME_MAX && frame % 2u == 0u && sr > 0.0f &&
              sr - sr == 0.0f,
          "frame-and-rate");
  double edges[64];
  uint32_t ne = 0;
  const double nyq = 0.5 * (double)sr, step = pow(2.0, 1.0 / (double)OMX_DEBLEED_BANDS_PER_OCT);
  edges[ne++] = 0.0;
  edges[ne++] = (double)OMX_DEBLEED_LOW_EDGE_HZ;
  while (ne < 63u && edges[ne - 1] * step < nyq) {
    edges[ne] = edges[ne - 1] * step;
    ne++;
  }
  edges[ne - 1] = nyq + 1.0;
  uint32_t raw_prev = 0xffffffffu, nb = 0;
  for (uint32_t k = 0; k <= frame / 2u; k++) {
    const double f = (double)k * (double)sr / (double)frame;
    uint32_t r = 0;
    while (r < ne && edges[r] <= f) r++;
    r -= 1u; /* the edges at or below f, less one */
    if (r != raw_prev) {
      nb++;
      raw_prev = r;
    }
    band[k] = (uint8_t)(nb - 1u);
  }
  OMX_POST(nb >= 1u && nb <= OMX_DEBLEED_INSTANCE_BANDS_MAX && band[0] == 0u && band[frame / 2u] == nb - 1u,
           "bands-cover-the-bins");
  return nb;
}

/** The canceller's bins' bands and mask for the armed frame.
 * @param s The instance, its block armed.
 * @pre `frame-armed`: the instance's frame is armed, `bins` one more than half the frame, at most
 *      OMX_DEBLEED_INSTANCE_BINS_MAX.
 * @post `bins-banded`: every bin's band is a detector band, and the DC bin is inside the canceller's mask.
 * @thread audio */
static inline void omx_debleed_mdf_bands(OmxDebleedInstance *s) {
  OMX_PRE(s != NULL && s->bins >= 2u && s->bins <= OMX_DEBLEED_INSTANCE_BINS_MAX && s->frame == 2u * (s->bins - 1u),
          "frame-armed");
  for (uint32_t k = 0; k < s->bins; k++) {
    const float f = (float)k * s->sr / (float)s->frame;
    uint32_t b = 0;
    while (b + 1u < OMX_DEBLEED_INSTANCE_MDF_BANDS && OMX_DEBLEED_INSTANCE_MDF_EDGES[b + 1u] <= f) b++;
    s->mdf.band[k] = (uint8_t)b;
    s->mdf.fmask[k] = f <= (float)OMX_DEBLEED_MDF_FMAX_HZ ? 1.0f : 0.0f;
  }
  OMX_POST(s->mdf.band[s->bins - 1u] < OMX_DEBLEED_INSTANCE_MDF_BANDS && s->mdf.fmask[0] == 1.0f, "bins-banded");
}

/** The canceller forgotten: zero filters, no spectra, the detector's floor unset.
 * @param m The canceller.
 * @pre `a-canceller`: `m` is a canceller.
 * @post `canceller-empty`: no block run, no foreground taken, the newest slot the first.
 * @thread audio */
static inline void omx_debleed_mdf_forget(OmxDebleedMdf *m) {
  OMX_PRE(m != NULL, "a-canceller");
  memset(m->wf_re, 0, sizeof m->wf_re);
  memset(m->wf_im, 0, sizeof m->wf_im);
  memset(m->wb_re, 0, sizeof m->wb_re);
  memset(m->wb_im, 0, sizeof m->wb_im);
  memset(m->x_re, 0, sizeof m->x_re);
  memset(m->x_im, 0, sizeof m->x_im);
  memset(m->xprev, 0, sizeof m->xprev);
  for (uint32_t f = 0; f < OMX_DEBLEED_INSTANCE_BINS_MAX; f++) m->sxx[f] = 1e-12f;
  for (uint32_t b = 0; b < OMX_DEBLEED_INSTANCE_MDF_BANDS; b++) {
    m->erl[b] = INFINITY;
    m->pds[b] = m->pxs[b] = m->ein[b] = m->eout[b] = 0.0;
  }
  m->ef = m->eb = 0.0;
  m->head = 0u;
  m->blk = 0u;
  m->fg_set = 0;
  OMX_POST(m->head == 0u && m->blk == 0u && m->fg_set == 0 && m->wf_re[0][0][0] == 0.0f && m->wb_re[0][0][0] == 0.0f,
           "canceller-empty");
}

/** The leak model, the tails and the detector forgotten, the gains back at unity: what `reset` does.
 * @param s The instance.
 * @pre `an-instance`: `s` is an instance.
 * @post `model-forgotten`: no block learned from, the model zero and every gain at unity.
 * @thread audio */
static inline void omx_debleed_instance_forget(OmxDebleedInstance *s) {
  OMX_PRE(s != NULL, "an-instance");
  memset(s->tail, 0, sizeof s->tail);
  memset(s->gw, 0, sizeof s->gw);
  for (uint32_t j = 0; j < OMX_DEBLEED_INSTANCE_FEATURES; j++)
    for (uint32_t b = 0; b < OMX_DEBLEED_INSTANCE_BANDS_MAX; b++) s->fn[j][b] = 1e-20;
  for (uint32_t b = 0; b < OMX_DEBLEED_INSTANCE_BANDS_MAX; b++) {
    s->erl[b] = INFINITY;
    s->pds[b] = s->pxs[b] = 0.0;
    s->g[b] = 1.0;
    s->gate[b] = 0u;
  }
  s->blk = 0u;
  omx_debleed_mdf_forget(&s->mdf);
  OMX_POST(s->blk == 0u && s->gw[0][0] == 0.0 && s->g[0] == 1.0 && s->g[OMX_DEBLEED_INSTANCE_BANDS_MAX - 1u] == 1.0,
           "model-forgotten");
}

/** The frames emptied: the block being filled, the one being read out, the previous blocks and the overlap. The
 * model is kept.
 * @param s The instance.
 * @pre `an-instance`: `s` is an instance.
 * @post `frames-empty`: no frame of a block filled and no crossfade under way.
 * @thread audio */
static inline void omx_debleed_instance_empty(OmxDebleedInstance *s) {
  OMX_PRE(s != NULL, "an-instance");
  memset(s->fin, 0, sizeof s->fin);
  memset(s->fref, 0, sizeof s->fref);
  memset(s->fout, 0, sizeof s->fout);
  memset(s->dprev, 0, sizeof s->dprev);
  memset(s->xprev, 0, sizeof s->xprev);
  memset(s->ola, 0, sizeof s->ola);
  memset(s->live, 0, sizeof s->live);
  memset(s->mdf.xprev, 0, sizeof s->mdf.xprev);
  s->pos = 0u;
  s->fade = 0u;
  OMX_POST(s->pos == 0u && s->fade == 0u && s->ola[0] == 0.0f, "frames-empty");
}

/** Arm the instance at a block: its frame, bands, window and poles, everything forgotten.
 * @param s The instance, its rate bound.
 * @param id The `block` id.
 * @pre `rate-bound-and-an-id`: the rate is bound, roomTailS positive, and `id` one of the `block` ids.
 * @post `armed`: the block, frame, bins and bands of `id`, the poles decays, the frames empty.
 * @thread audio */
static inline void omx_debleed_instance_arm(OmxDebleedInstance *s, uint32_t id) {
  OMX_PRE(s != NULL && s->sr > 0.0f && s->room_tail_s > 0.0f && id < OMX_DEBLEED_BLOCKS_COUNT, "rate-bound-and-an-id");
  s->block_id = id;
  s->block = OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[id];
  s->frame = 2u * s->block;
  s->bins = s->block + 1u;
  s->bands = omx_debleed_bands(s->band, s->frame, s->sr);
  for (uint32_t i = 0; i < s->frame; i++)
    s->win[i] = (float)sqrt(0.5 - 0.5 * cos(2.0 * M_PI * (double)i / (double)s->frame));
  s->a_det = omx_debleed_pole(OMX_DEBLEED_DETECT_MS_DOUBLE, s->block, s->sr);
  s->a_att = omx_debleed_pole(OMX_DEBLEED_ATTACK_MS_DOUBLE, s->block, s->sr);
  s->a_rel = omx_debleed_pole(OMX_DEBLEED_RELEASE_MS_DOUBLE, s->block, s->sr);
  s->a_norm = omx_debleed_pole(OMX_DEBLEED_NORM_MS_DOUBLE, s->block, s->sr);
  s->a_sxx = omx_debleed_pole(OMX_DEBLEED_MDF_SPECTRUM_MS_DOUBLE, s->block, s->sr);
  s->a_energy = omx_debleed_pole(OMX_DEBLEED_MDF_ENERGY_MS_DOUBLE, s->block, s->sr);
  s->rise = pow(10.0, (double)OMX_DEBLEED_FLOOR_RISE_DB_PER_S / 10.0 * (double)s->block / (double)s->sr);
  s->alpha = pow(10.0, -6.0 * (double)s->block / ((double)s->room_tail_s * (double)s->sr));
  omx_debleed_mdf_bands(s);
  omx_debleed_instance_empty(s);
  omx_debleed_instance_forget(s);
  OMX_POST(s->block == OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[id] && s->frame == 2u * s->block && s->bins == s->block + 1u &&
               s->bands >= 1u && s->bands <= OMX_DEBLEED_INSTANCE_BANDS_MAX && s->a_det < 1.0 && s->a_rel < 1.0 &&
               s->alpha < 1.0 && s->pos == 0u,
           "armed");
}

/** Bind an instance to its rate. Returns 1 when usable, 0 when not: the rate must be one of the oracle set. It comes
 * up at its declared defaults, armed at the 128-frame block. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, one of the oracle set.
 * @return 1 when usable, 0 when not: a rate the console does not declare (the oracle set, 32 to 192 kHz) is refused,
 *         `ready` stays clear and run() is the identity.
 * @pre none (a null instance or a rate outside the oracle set is refused, 0).
 * @post `up-at-defaults`: refused, or ready, engaged and steady at the default block.
 * @thread control */
static inline int omx_debleed_instance_init(OmxDebleedInstance *s, float sr) {
  if (!omx_instance_bind(s, sizeof(*s), sr)) return 0;
  s->sr = sr;
  s->ready = 1;
  s->room_tail_s = (float)OMX_DEBLEED_ROOM_TAIL_S_RANGE_DEFAULT;
  omx_debleed_instance_arm(s, (uint32_t)OMX_DEBLEED_BLOCKS_DEFAULT);
  omx_debleed_instance_resolve(s, 0, (float)OMX_DEBLEED_DEPTH_DB_RANGE_DEFAULT, (float)OMX_DEBLEED_SENSITIVITY_RANGE_DEFAULT,
                               (float)OMX_DEBLEED_PROTECT_DB_RANGE_DEFAULT, (float)OMX_DEBLEED_ROOM_TAIL_S_RANGE_DEFAULT,
                               (float)OMX_DEBLEED_LEARN_SPEED_RANGE_DEFAULT, (float)OMX_DEBLEED_FREEZE_DB_RANGE_DEFAULT,
                               (int)OMX_DEBLEED_BLOCKS_DEFAULT, (int)OMX_DEBLEED_LEARNS_DEFAULT, (int)OMX_DEBLEED_RESETS_DEFAULT,
                               (float)OMX_DEBLEED_MIX_PCT_RANGE_DEFAULT, (int)OMX_DEBLEED_CANCELS_DEFAULT);
  s->fade = 0u; /* it comes up steady, engaged: its first resolve is no change of body */
  OMX_POST(s->ready && s->enabled && s->fade == 0u &&
               s->block == OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[(uint32_t)OMX_DEBLEED_BLOCKS_DEFAULT],
           "up-at-defaults");
  return 1;
}

/** A choice argument as an id: its integer inside [0, count), anything else the default.
 * @param v The argument.
 * @param count The choice's ids.
 * @param dflt The default id.
 * @return An id, in [0, count).
 * @pre `default-is-an-id`: the default is one of the `count` ids.
 * @post `an-id`: the id is in [0, count).
 * @thread audio */
static inline int omx_debleed_choice(int v, unsigned count, int dflt) {
  OMX_PRE(dflt >= 0 && (unsigned)dflt < count, "default-is-an-id");
  const int id = v >= 0 && (unsigned)v < count ? v : dflt;
  OMX_POST(id >= 0 && (unsigned)id < count, "an-id");
  return id;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "debleed/instance-resolve"
/**
 * Resolve the host's control values for one cycle. `bypass` non-zero makes run() the identity. The arguments are the
 * kernel's contract controls in their declared order, each clamped into its travel, a non-finite travel reading as its
 * default and a choice outside its ids as its default. A change of `block` re-arms the instance; an off to on edge of
 * `reset` forgets the model, and while it stays on nothing is learned (the instance passes at unity). A bypass makes the
 * output the input, bit for bit, at latency 0 (the house rule); the analysis keeps running, and each change of body is
 * one B-frame constant-gain crossfade between the processed output and the input.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity, at latency 0, after a B-frame crossfade.
 * @param depth_db depthDb, -30 to 0 dB, default -12: the most a band is cut where only bleed is heard.
 * @param sensitivity sensitivity, 1 to 3, default 1.5: the predicted-bleed multiplier at which a band is fully cut.
 * @param protect_db protectDb, 3 to 15 dB, default 9: how far above its bleed a band is left at unity.
 * @param room_tail_s roomTailS, 0.2 to 2 s, default 0.8: the references' tails' 60 dB decay.
 * @param learn_speed learnSpeed, 0 to 1, default 0.2: the model's NLMS step.
 * @param freeze_db freezeDb, 3 to 20 dB, default 10: the own-source detector's threshold.
 * @param block block, an id of DEBLEED_BLOCKS, default b128: the analysis block.
 * @param learn learn, an id of DEBLEED_LEARNS, default learn: hold freezes the model.
 * @param reset reset, an id of DEBLEED_RESETS, default off: on forgets the model and holds it empty (unity) while it
 *        stays on; off learns again from nothing.
 * @param mix_pct mixPct, 0 to 100 \%, default 100: the share of the cut applied.
 * @param cancel cancel, an id of DEBLEED_CANCELS, default off: the waveform canceller ahead of the suppressor.
 * @pre `armed`: a ready instance is armed at one of its `block` ids.
 * @post `controls-inside-the-travels`: the floor, the mix and the step inside [0, 1], sensitivity at least 1. A
 *       sensitivity over protect is lawful: the expander's top is then held just above it.
 * @thread audio
 */
static inline void omx_debleed_instance_resolve(OmxDebleedInstance *s, int bypass, float depth_db, float sensitivity,
                                                float protect_db, float room_tail_s, float learn_speed, float freeze_db,
                                                int block, int learn, int reset, float mix_pct, int cancel) {
  if (!s || !s->ready) return;
  OMX_PRE(s->block_id < OMX_DEBLEED_BLOCKS_COUNT && s->block == OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[s->block_id], "armed");
  const float dp = omx_clamp_or(depth_db, (float)OMX_DEBLEED_DEPTH_DB_RANGE_MIN, (float)OMX_DEBLEED_DEPTH_DB_RANGE_MAX,
                                (float)OMX_DEBLEED_DEPTH_DB_RANGE_DEFAULT);
  const float ov = omx_clamp_or(sensitivity, (float)OMX_DEBLEED_SENSITIVITY_RANGE_MIN, (float)OMX_DEBLEED_SENSITIVITY_RANGE_MAX,
                                (float)OMX_DEBLEED_SENSITIVITY_RANGE_DEFAULT);
  const float op = omx_clamp_or(protect_db, (float)OMX_DEBLEED_PROTECT_DB_RANGE_MIN, (float)OMX_DEBLEED_PROTECT_DB_RANGE_MAX,
                                (float)OMX_DEBLEED_PROTECT_DB_RANGE_DEFAULT);
  const float rt = omx_clamp_or(room_tail_s, (float)OMX_DEBLEED_ROOM_TAIL_S_RANGE_MIN, (float)OMX_DEBLEED_ROOM_TAIL_S_RANGE_MAX,
                                (float)OMX_DEBLEED_ROOM_TAIL_S_RANGE_DEFAULT);
  const float lsp = omx_clamp_or(learn_speed, (float)OMX_DEBLEED_LEARN_SPEED_RANGE_MIN, (float)OMX_DEBLEED_LEARN_SPEED_RANGE_MAX,
                                (float)OMX_DEBLEED_LEARN_SPEED_RANGE_DEFAULT);
  const float fz = omx_clamp_or(freeze_db, (float)OMX_DEBLEED_FREEZE_DB_RANGE_MIN, (float)OMX_DEBLEED_FREEZE_DB_RANGE_MAX,
                                (float)OMX_DEBLEED_FREEZE_DB_RANGE_DEFAULT);
  const int bk = omx_debleed_choice(block, OMX_DEBLEED_BLOCKS_COUNT, (int)OMX_DEBLEED_BLOCKS_DEFAULT);
  const int ln = omx_debleed_choice(learn, OMX_DEBLEED_LEARNS_COUNT, (int)OMX_DEBLEED_LEARNS_DEFAULT);
  const int rst = omx_debleed_choice(reset, OMX_DEBLEED_RESETS_COUNT, (int)OMX_DEBLEED_RESETS_DEFAULT);
  const float mx = omx_clamp_or(mix_pct, (float)OMX_DEBLEED_MIX_PCT_RANGE_MIN, (float)OMX_DEBLEED_MIX_PCT_RANGE_MAX,
                                (float)OMX_DEBLEED_MIX_PCT_RANGE_DEFAULT);
  const int cn = omx_debleed_choice(cancel, OMX_DEBLEED_CANCELS_COUNT, (int)OMX_DEBLEED_CANCELS_DEFAULT);
  s->floor = pow(10.0, (double)dp / 20.0);
  s->over = (double)ov;
  s->r_open = pow(10.0, (double)op / 10.0);
  s->freeze = pow(10.0, (double)fz / 10.0);
  s->hold = ln == (int)OMX_DEBLEED_LEARNS_HOLD;
  s->mu = s->hold ? 0.0 : (double)lsp;
  s->depth = (double)mx * 0.01;
  if (rt != s->room_tail_s) {
    s->room_tail_s = rt;
    s->alpha = pow(10.0, -6.0 * (double)s->block / ((double)rt * (double)s->sr));
  }
  if ((uint32_t)bk != s->block_id) omx_debleed_instance_arm(s, (uint32_t)bk);
  if (rst == (int)OMX_DEBLEED_RESETS_ON && s->reset_was != (int)OMX_DEBLEED_RESETS_ON) omx_debleed_instance_forget(s);
  s->reset_was = rst;
  s->resetting = rst == (int)OMX_DEBLEED_RESETS_ON;
  if (cn && !s->cancel) omx_debleed_mdf_forget(&s->mdf);
  s->cancel = cn == (int)OMX_DEBLEED_CANCELS_ON;
  /* a change of body is the house's one-block constant-gain crossfade, B frames long (omx_wetdry_xfade_block's law) */
  if ((!bypass) != s->enabled) s->fade = s->block;
  s->enabled = !bypass;
  OMX_POST(s->floor > 0.0 && s->floor <= 1.0 && s->depth >= 0.0 && s->depth <= 1.0 && s->over >= 1.0 && s->mu >= 0.0 &&
               s->mu <= 1.0,
           "controls-inside-the-travels");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "debleed/fft"
/** The one-sided spectrum of a real frame, bins 0 to N/2, by the complex transform: `re`, `im` hold the frame's
 * spectrum on return, all N bins.
 * @param re The spectrum's real part out, `n` words.
 * @param im Its imaginary part out, `n` words.
 * @param x The frame, `n` frames; may not alias `re` or `im`.
 * @param n The frame, a power of two, 2 to OMX_DEBLEED_INSTANCE_FRAME_MAX.
 * @pre `a-frame`: three arrays and a power-of-two frame.
 * @post `real-dc`: a finite spectrum's DC bin is real, the frame being real.
 * @thread audio */
static inline void omx_debleed_rfft(float *re, float *im, const float *x, uint32_t n) {
  OMX_PRE(re != NULL && im != NULL && x != NULL && n >= 2u && n <= OMX_DEBLEED_INSTANCE_FRAME_MAX && (n & (n - 1u)) == 0u,
          "a-frame");
  memcpy(re, x, n * sizeof(float));
  memset(im, 0, n * sizeof(float));
  omx_fft_radix2(re, im, n);
  OMX_POST(!omx_block_finite(re, n) || im[0] == 0.0f, "real-dc");
}

/** The real frame of a one-sided spectrum (bins 0 to N/2 of `re`, `im`), into `x`, N frames: the Hermitian spectrum's
 * inverse, its imaginary part discarded. `re` and `im` are scratch.
 * @param x The frame out, `n` frames.
 * @param re The spectrum's real part, bins 0 to N/2 read; scratch.
 * @param im Its imaginary part, bins 0 to N/2 read; scratch.
 * @param n The frame, a power of two, 2 to OMX_DEBLEED_INSTANCE_FRAME_MAX.
 * @pre `a-frame`: three arrays and a power-of-two frame.
 * @post `finite-frame`: a finite transform is a finite frame.
 * @thread audio */
static inline void omx_debleed_irfft(float *x, float *re, float *im, uint32_t n) {
  OMX_PRE(re != NULL && im != NULL && x != NULL && n >= 2u && n <= OMX_DEBLEED_INSTANCE_FRAME_MAX && (n & (n - 1u)) == 0u,
          "a-frame");
  const uint32_t h = n / 2u;
  for (uint32_t k = 1; k < h; k++) {
    re[n - k] = re[k];
    im[n - k] = -im[k];
  }
  /* x = Re(FFT(conj(X))) / N */
  for (uint32_t k = 0; k < n; k++) im[k] = -im[k];
  omx_fft_radix2(re, im, n);
  const float inv = 1.0f / (float)n;
  for (uint32_t k = 0; k < n; k++) x[k] = re[k] * inv;
  OMX_POST(!omx_block_finite(re, n) || omx_block_finite(x, n), "finite-frame");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "debleed/mdf"
/** The waveform canceller over one block: `out` is the target less its predicted waveform, the background filter
 * adapting where the detector lets it, the foreground taking it when better, the do-no-harm guard shrinking a band that
 * comes out louder than it went in. The reference implementation's MDF without its post-filter.
 * @param s The instance, armed.
 * @param d The target's block, B frames.
 * @param out The block out, B frames; may not alias `d`.
 * @pre `armed-block`: an armed instance, and a block in and a separate block out.
 * @post `one-block-on`: one block more run, the newest partition's slot one of the partitions.
 * @thread audio */
static inline void omx_debleed_mdf_block(OmxDebleedInstance *s, const float *d, float *out) {
  OMX_PRE(s != NULL && d != NULL && out != NULL && d != out && s->block >= 1u && s->block <= OMX_DEBLEED_INSTANCE_BLOCK_MAX &&
              s->frame == 2u * s->block,
          "armed-block");
  OmxDebleedMdf *m = &s->mdf;
  const uint32_t blk_was = m->blk;
  (void)blk_was; /* read by the POST alone, which a build without OMX_CONTRACTS compiles out */
  const uint32_t B = s->block, N = s->frame, F = s->bins, P = OMX_DEBLEED_INSTANCE_MDF_PARTITIONS, K = OMX_DEBLEED_INSTANCE_REFS;
  float *re = s->wre, *im = s->wim;
  m->head = (m->head + P - 1u) % P;
  const uint32_t h0 = m->head;
  float frame[OMX_DEBLEED_INSTANCE_FRAME_MAX];
  float x0p[OMX_DEBLEED_INSTANCE_BINS_MAX];
  memset(x0p, 0, sizeof x0p);
  for (uint32_t k = 0; k < K; k++) {
    memcpy(frame, m->xprev[k], B * sizeof(float));
    memcpy(frame + B, s->fref[k], B * sizeof(float));
    memcpy(m->xprev[k], s->fref[k], B * sizeof(float));
    omx_debleed_rfft(re, im, frame, N);
    for (uint32_t f = 0; f < F; f++) {
      m->x_re[h0][k][f] = re[f];
      m->x_im[h0][k][f] = im[f];
      x0p[f] += re[f] * re[f] + im[f] * im[f];
    }
  }
  /* the predicted bleed, foreground and background: y = irfft(sum W X)[B:] */
  float yf[OMX_DEBLEED_INSTANCE_BLOCK_MAX], ef[OMX_DEBLEED_INSTANCE_BLOCK_MAX], eb[OMX_DEBLEED_INSTANCE_BLOCK_MAX];
  for (int pass = 0; pass < 2; pass++) {
    float (*wr)[OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BINS_MAX] = pass == 0 ? m->wf_re : m->wb_re;
    float (*wi)[OMX_DEBLEED_INSTANCE_REFS][OMX_DEBLEED_INSTANCE_BINS_MAX] = pass == 0 ? m->wf_im : m->wb_im;
    for (uint32_t f = 0; f < F; f++) {
      double ar = 0.0, ai = 0.0;
      for (uint32_t p = 0; p < P; p++) {
        const uint32_t slot = (h0 + p) % P;
        for (uint32_t k = 0; k < K; k++) {
          const double a = wr[p][k][f], b = wi[p][k][f], c = m->x_re[slot][k][f], e = m->x_im[slot][k][f];
          ar += a * c - b * e;
          ai += a * e + b * c;
        }
      }
      re[f] = (float)ar;
      im[f] = (float)ai;
    }
    omx_debleed_irfft(frame, re, im, N);
    for (uint32_t i = 0; i < B; i++) {
      if (pass == 0) {
        yf[i] = frame[B + i];
        ef[i] = d[i] - yf[i];
      } else {
        eb[i] = d[i] - frame[B + i];
      }
    }
  }
  /* the detector per band: target over summed references, its minimum tracked */
  memset(frame, 0, B * sizeof(float));
  memcpy(frame + B, d, B * sizeof(float));
  omx_debleed_rfft(re, im, frame, N);
  double pd[OMX_DEBLEED_INSTANCE_MDF_BANDS] = {0}, px[OMX_DEBLEED_INSTANCE_MDF_BANDS] = {0};
  float sxx_max = 0.0f;
  for (uint32_t f = 0; f < F; f++) {
    m->sxx[f] = (float)(s->a_sxx * (double)m->sxx[f] + (1.0 - s->a_sxx) * (double)x0p[f]);
    if (m->sxx[f] > sxx_max) sxx_max = m->sxx[f];
    pd[m->band[f]] += (double)re[f] * re[f] + (double)im[f] * im[f];
    px[m->band[f]] += 0.5 * (double)x0p[f];
  }
  const double a = m->blk == 0u ? 0.0 : s->a_det;
  uint8_t gate_b[OMX_DEBLEED_INSTANCE_MDF_BANDS];
  for (uint32_t b = 0; b < OMX_DEBLEED_INSTANCE_MDF_BANDS; b++) {
    m->pds[b] = a * m->pds[b] + (1.0 - a) * pd[b];
    m->pxs[b] = a * m->pxs[b] + (1.0 - a) * px[b];
    const double rs = (m->pds[b] + 1e-20) / (m->pxs[b] + 1e-20);
    const int act = m->pxs[b] > (double)OMX_DEBLEED_REF_FLOOR_DOUBLE * (double)B;
    if (act) m->erl[b] = fmin(m->erl[b] * s->rise, rs);
    gate_b[b] = (uint8_t)(act && rs < m->erl[b] * s->freeze);
  }
  /* the background's NLMS, gated per bin by its band, then the gradient constraint on one partition */
  uint32_t gated = 0;
  for (uint32_t f = 0; f < F; f++) gated += gate_b[m->band[f]];
  if (gated) {
    memset(frame, 0, B * sizeof(float));
    memcpy(frame + B, eb, B * sizeof(float));
    omx_debleed_rfft(re, im, frame, N);
    for (uint32_t f = 0; f < F; f++) {
      if (!gate_b[m->band[f]] || m->fmask[f] == 0.0f) continue;
      const double st = (double)OMX_DEBLEED_MDF_MU / (double)P /
                        ((double)m->sxx[f] + 1e-10 + 1e-6 * (double)sxx_max);
      const double er = (double)re[f] * st, ei = (double)im[f] * st;
      for (uint32_t p = 0; p < P; p++) {
        const uint32_t slot = (h0 + p) % P;
        for (uint32_t k = 0; k < K; k++) {
          const double c = m->x_re[slot][k][f], e = m->x_im[slot][k][f];
          m->wb_re[p][k][f] += (float)(c * er + e * ei);
          m->wb_im[p][k][f] += (float)(c * ei - e * er);
        }
      }
    }
    const uint32_t j = m->blk % P;
    for (uint32_t k = 0; k < K; k++) {
      memcpy(re, m->wb_re[j][k], F * sizeof(float));
      memcpy(im, m->wb_im[j][k], F * sizeof(float));
      omx_debleed_irfft(frame, re, im, N);
      memset(frame + B, 0, B * sizeof(float));
      omx_debleed_rfft(re, im, frame, N);
      memcpy(m->wb_re[j][k], re, F * sizeof(float));
      memcpy(m->wb_im[j][k], im, F * sizeof(float));
    }
  }
  /* do no harm: a band whose output runs louder than its input shrinks its filters there */
  memset(frame, 0, B * sizeof(float));
  memcpy(frame + B, ef, B * sizeof(float));
  omx_debleed_rfft(re, im, frame, N);
  double po[OMX_DEBLEED_INSTANCE_MDF_BANDS] = {0};
  for (uint32_t f = 0; f < F; f++) po[m->band[f]] += (double)re[f] * re[f] + (double)im[f] * im[f];
  const double harm = pow(10.0, (double)OMX_DEBLEED_MDF_HARM_DB_DOUBLE / 10.0);
  uint8_t bad[OMX_DEBLEED_INSTANCE_MDF_BANDS];
  for (uint32_t b = 0; b < OMX_DEBLEED_INSTANCE_MDF_BANDS; b++) {
    m->ein[b] = s->a_norm * m->ein[b] + (1.0 - s->a_norm) * pd[b];
    m->eout[b] = s->a_norm * m->eout[b] + (1.0 - s->a_norm) * po[b];
    bad[b] = (uint8_t)(m->eout[b] > harm * m->ein[b]);
  }
  for (uint32_t f = 0; f < F; f++) {
    if (!bad[m->band[f]]) continue;
    for (uint32_t p = 0; p < P; p++)
      for (uint32_t k = 0; k < K; k++) {
        m->wf_re[p][k][f] *= 0.8f;
        m->wf_im[p][k][f] *= 0.8f;
        m->wb_re[p][k][f] *= 0.8f;
        m->wb_im[p][k][f] *= 0.8f;
      }
  }
  /* the pair: the foreground takes a better background, the background goes back to a worse-diverged foreground */
  double sf = 0.0, sb = 0.0;
  for (uint32_t i = 0; i < B; i++) {
    sf += (double)ef[i] * ef[i];
    sb += (double)eb[i] * eb[i];
  }
  m->ef = s->a_energy * m->ef + (1.0 - s->a_energy) * sf;
  m->eb = s->a_energy * m->eb + (1.0 - s->a_energy) * sb;
  if (m->eb < 0.8 * m->ef && (double)gated / (double)F > 0.3) {
    memcpy(m->wf_re, m->wb_re, sizeof m->wf_re);
    memcpy(m->wf_im, m->wb_im, sizeof m->wf_im);
    m->ef = m->eb;
    m->fg_set = 1;
  } else if (m->fg_set && m->eb > 2.0 * m->ef) {
    memcpy(m->wb_re, m->wf_re, sizeof m->wb_re);
    memcpy(m->wb_im, m->wf_im, sizeof m->wb_im);
    m->eb = m->ef;
  }
  m->blk++;
  for (uint32_t i = 0; i < B; i++) out[i] = d[i] - yf[i];
  OMX_POST(m->blk == blk_was + 1u && m->head < P, "one-block-on");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "debleed/block"
/** The suppressor over one finished block: analyse, predict, detect, learn, gain, resynthesise into `fout`.
 * @param s The instance, armed, its `fin` and `fref` full.
 * @param d The target's block, B frames (the canceller's output when it runs).
 * @pre `block-full`: an armed instance whose block is full, and the target's block.
 * @post `never-a-boost`: one block more learned from, and no band's gain above unity (the suppressor only cuts).
 * @thread audio */
static inline void omx_debleed_block(OmxDebleedInstance *s, const float *d) {
  OMX_PRE(s != NULL && d != NULL && s->block >= 1u && s->pos == s->block && s->bands >= 1u &&
              s->bands <= OMX_DEBLEED_INSTANCE_BANDS_MAX,
          "block-full");
  const uint32_t blk_was = s->blk;
  (void)blk_was; /* read by the POST alone, which a build without OMX_CONTRACTS compiles out */
  const uint32_t B = s->block, N = s->frame, F = s->bins, NB = s->bands, K = OMX_DEBLEED_INSTANCE_REFS;
  float frame[OMX_DEBLEED_INSTANCE_FRAME_MAX];
  /* the target's spectrum, all N bins kept for the resynthesis */
  for (uint32_t i = 0; i < B; i++) {
    frame[i] = s->dprev[i] * s->win[i];
    frame[B + i] = d[i] * s->win[B + i];
  }
  memcpy(s->dprev, d, B * sizeof(float));
  omx_debleed_rfft(s->dre, s->dim, frame, N);
  for (uint32_t b = 0; b < NB; b++) s->db[b] = 0.0;
  for (uint32_t f = 0; f < F; f++) s->db[s->band[f]] += (double)s->dre[f] * s->dre[f] + (double)s->dim[f] * s->dim[f];
  /* each reference's band powers and tail; a silent frame is skipped, its powers zero */
  for (uint32_t k = 0; k < K; k++) {
    int nz = 0;
    for (uint32_t i = 0; i < B && !nz; i++) nz = s->fref[k][i] != 0.0f;
    const int live = nz || s->live[k];
    s->live[k] = (uint8_t)nz;
    for (uint32_t b = 0; b < NB; b++) s->xb[k][b] = 0.0;
    if (live) {
      for (uint32_t i = 0; i < B; i++) {
        frame[i] = s->xprev[k][i] * s->win[i];
        frame[B + i] = s->fref[k][i] * s->win[B + i];
      }
      omx_debleed_rfft(s->wre, s->wim, frame, N);
      for (uint32_t f = 0; f < F; f++)
        s->xb[k][s->band[f]] += (double)s->wre[f] * s->wre[f] + (double)s->wim[f] * s->wim[f];
    }
    memcpy(s->xprev[k], s->fref[k], B * sizeof(float));
    for (uint32_t b = 0; b < NB; b++) s->tail[k][b] = fmax(s->xb[k][b], s->alpha * s->tail[k][b]);
  }
  /* the predicted bleed, the detector, the model's step */
  const double a = s->blk == 0u ? 0.0 : s->a_det;
  uint32_t learning = 0;
  double ptot = 0.0;
  for (uint32_t b = 0; b < NB; b++) {
    double p = 0.0, px = 0.0;
    for (uint32_t k = 0; k < K; k++) {
      p += s->gw[k][b] * s->xb[k][b] + s->gw[K + k][b] * s->tail[k][b];
      px += s->xb[k][b];
    }
    s->pb[b] = p;
    ptot += p;
    s->pds[b] = a * s->pds[b] + (1.0 - a) * s->db[b];
    s->pxs[b] = a * s->pxs[b] + (1.0 - a) * px;
    const double rs = (s->pds[b] + 1e-20) / (s->pxs[b] + 1e-20);
    const int act = s->pxs[b] > (double)OMX_DEBLEED_REF_FLOOR_DOUBLE * (double)B;
    if (act) s->erl[b] = fmin(s->erl[b] * s->rise, rs);
    s->gate[b] = (uint8_t)(act && rs < s->erl[b] * s->freeze);
    learning += s->gate[b];
  }
  if (learning && s->mu > 0.0 && !s->resetting) {
    for (uint32_t b = 0; b < NB; b++) {
      double f2 = 0.0, fns = 0.0;
      for (uint32_t j = 0; j < 2u * K; j++) {
        const double x = j < K ? s->xb[j][b] : s->tail[j - K][b];
        s->fn[j][b] = s->a_norm * s->fn[j][b] + (1.0 - s->a_norm) * x * x;
        f2 += x * x;
        fns += s->fn[j][b];
      }
      if (!s->gate[b]) continue;
      const double e = s->db[b] - s->pb[b];
      const double st = s->mu / (f2 + 1e-3 * fns + 1e-30);
      for (uint32_t j = 0; j < 2u * K; j++) {
        const double x = j < K ? s->xb[j][b] : s->tail[j - K][b];
        s->gw[j][b] = fmax(0.0, s->gw[j][b] + st * e * x);
      }
    }
  }
  /* the expander per band, keyed by D/P: unity at protect, the floor at sensitivity, dB-linear between */
  const double lo = log(s->over), hi = log(fmax(s->r_open, s->over * 1.01));
  double dsum = 0.0, gsum = 0.0;
  for (uint32_t b = 0; b < NB; b++) {
    /* no predicted bleed is no cut: a band the model predicts nothing in stays at unity, so an onset after digital
     * silence is not met by a gain still coming back from the floor */
    double x = 0.0;
    if (s->pb[b] > 1e-30) {
      const double r = (s->db[b] + 1e-20) / (s->pb[b] + 1e-20);
      x = (hi - log(r)) / (hi - lo);
      x = x < 0.0 ? 0.0 : x > 1.0 ? 1.0 : x;
    }
    double g = pow(s->floor, x);
    g = 1.0 - s->depth * (1.0 - g);
    s->g[b] = g < s->g[b] ? s->a_att * s->g[b] + (1.0 - s->a_att) * g : s->a_rel * s->g[b] + (1.0 - s->a_rel) * g;
    dsum += s->db[b];
    gsum += s->g[b] * s->g[b] * s->db[b];
  }
  /* the gained spectrum, resynthesised: sqrt-Hann on both sides, overlap-add at hop B */
  for (uint32_t f = 0; f < F; f++) {
    const float g = (float)s->g[s->band[f]];
    s->wre[f] = s->dre[f] * g;
    s->wim[f] = s->dim[f] * g;
  }
  omx_debleed_irfft(frame, s->wre, s->wim, N);
  for (uint32_t i = 0; i < B; i++) {
    s->fout[i] = s->ola[i] + frame[i] * s->win[i];
    s->ola[i] = frame[B + i] * s->win[B + i];
  }
  s->blk++;
  s->reduction_db = dsum > 1e-30 ? (float)(10.0 * log10(gsum / dsum)) : 0.0f;
  const double ms = 4.0 * ptot / ((double)N * (double)N);
  s->bleed_db = ms > 1e-12 ? (float)(10.0 * log10(ms)) : -120.0f;
  if (s->bleed_db > 0.0f) s->bleed_db = 0.0f;
  s->learning_bands = (float)learning;
  int boost = 0;
  for (uint32_t b = 0; b < NB; b++) boost |= s->g[b] > 1.0 + 1e-9;
  (void)boost;
  OMX_POST(s->blk == blk_was + 1u && !boost, "never-a-boost");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "debleed/instance-run"
/**
 * THE AUDIO CALLBACK'S WHOLE SHARE: the target and its references into the block, a finished block out, delayed by
 * the latency. `in` and `out` may alias. Not ready is the identity and moves no state; bypassed is the identity too, the
 * analysis still running; a change of body crossfades over B frames from the one to the other, constant gain. A word of
 * the target or of a reference that no sound can be counts as 0 (sample.h), but for a target the steady bypass hands on.
 * @param s The instance; null or not ready leaves `out` holding `in`.
 * @param in The target, `n` frames.
 * @param refs The references, `k` pointers of `n` frames each; a null pointer, or any reference from `k` on, is silence.
 * @param k The references handed, at most OMX_DEBLEED_INSTANCE_REFS (more are not read).
 * @param out The output, `n` frames, may be `in`.
 * @param n The block length, frames; a null port or 0 touches nothing.
 * @pre none (any float word may come in, on the target and on the references).
 * @post `block-position-kept`: the frames of the block filled stay short of a block. `finite-out`: while the face is not
 *       bypassed, `out` is finite.
 * @thread audio
 */
static inline void omx_debleed_instance_run(OmxDebleedInstance *s, const float *in, const float *const *refs, uint32_t k,
                                            float *out, uint32_t n) {
  if (!in || !out || n == 0u) return;
  if (out != in) memmove(out, in, n * sizeof(float));
  if (!s || !s->ready) return;
  if (k > OMX_DEBLEED_INSTANCE_REFS) k = OMX_DEBLEED_INSTANCE_REFS;
  uint32_t o = 0u;
  while (o < n) {
    const uint32_t m = s->block - s->pos < n - o ? s->block - s->pos : n - o;
    for (uint32_t r = 0; r < OMX_DEBLEED_INSTANCE_REFS; r++) {
      if (r < k && refs && refs[r]) {
        memcpy(s->fref[r] + s->pos, refs[r] + o, m * sizeof(float));
        omx_sample_clean_block(s->fref[r] + s->pos, m);
      } else
        memset(s->fref[r] + s->pos, 0, m * sizeof(float));
    }
    for (uint32_t i = 0; i < m; i++) {
      const float raw = out[o + i], x = omx_sample_clean(raw);
      const float wet = s->fout[s->pos + i];
      if (s->fade) {
        /* omx_wetdry_xfade_block's sample, `from + (to - from)·(k/B)`, k counting the fade from 0 */
        const float from = s->enabled ? x : wet, to = s->enabled ? wet : x;
        out[o + i] = from + (to - from) * ((1.0f / (float)s->block) * (float)(s->block - s->fade));
        s->fade--;
      } else {
        out[o + i] = s->enabled ? wet : raw;
      }
      s->fin[s->pos + i] = x;
    }
    s->pos += m;
    o += m;
    if (s->pos == s->block) {
      if (s->cancel) {
        omx_debleed_mdf_block(s, s->fin, s->dmdf);
        omx_debleed_block(s, s->dmdf);
      } else {
        omx_debleed_block(s, s->fin);
      }
      s->pos = 0u;
    }
  }
  OMX_POST(s->pos < s->block, "block-position-kept");
  OMX_POST(!s->enabled || omx_block_finite(out, n), "finite-out");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "debleed/readout"
/** The frames of latency the instance introduces now: 2B engaged, 0 bypassed (the house rule), not ready or null.
 * @param s The instance.
 * @return 2B frames, or 0.
 * @pre none (null or not ready reads 0).
 * @post `latency-two-blocks-or-none`: 0 or twice the armed block.
 * @thread audio */
static inline uint32_t omx_debleed_instance_latency(const OmxDebleedInstance *s) {
  const uint32_t l = s && s->ready && s->enabled ? 2u * s->block : 0u;
  OMX_POST(l == 0u || l == 2u * s->block, "latency-two-blocks-or-none");
  return l;
}

/** The reductionDb readout: the last block's cut over the whole spectrum, dB, 0 or below.
 * @param s The instance; null reads 0.
 * @return dB.
 * @pre none (null reads 0).
 * @post `a-cut`: no reading above 0 dB.
 * @thread audio */
static inline float omx_debleed_instance_reduction_db(const OmxDebleedInstance *s) {
  const float r = s ? s->reduction_db : 0.0f;
  OMX_POST(!(r > 1e-3f), "a-cut");
  return r;
}

/** The bleedDb readout: the bleed the model predicts in the last block, dBFS.
 * @param s The instance; null reads -120.
 * @return dBFS, -120 to 0.
 * @pre none (null reads -120).
 * @post `at-most-full-scale`: no reading above 0 dBFS.
 * @thread audio */
static inline float omx_debleed_instance_bleed_db(const OmxDebleedInstance *s) {
  const float r = s ? s->bleed_db : -120.0f;
  OMX_POST(!(r > 0.0f), "at-most-full-scale");
  return r;
}

/** The learningBands readout: the bands the detector let the model learn from in the last block; the LEARN lamp is lit
 * above 0.
 * @param s The instance; null reads 0.
 * @return Bands, 0 to the armed bands.
 * @pre none (null reads 0).
 * @post `bands-counted`: 0 to OMX_DEBLEED_INSTANCE_BANDS_MAX.
 * @thread audio */
static inline float omx_debleed_instance_learning_bands(const OmxDebleedInstance *s) {
  const float r = s ? s->learning_bands : 0.0f;
  OMX_POST(r >= 0.0f && r <= (float)OMX_DEBLEED_INSTANCE_BANDS_MAX, "bands-counted");
  return r;
}

/** The bands the instance is armed with.
 * @param s The instance; null reads 0.
 * @return The bands, at most OMX_DEBLEED_INSTANCE_BANDS_MAX.
 * @pre none (null reads 0).
 * @post `at-most-bands-max`: at most OMX_DEBLEED_INSTANCE_BANDS_MAX.
 * @thread audio */
static inline uint32_t omx_debleed_instance_bands(const OmxDebleedInstance *s) {
  const uint32_t b = s ? s->bands : 0u;
  OMX_POST(b <= OMX_DEBLEED_INSTANCE_BANDS_MAX, "at-most-bands-max");
  return b;
}

/** A band's gain now, dB: its cut, 0 or below.
 * @param s The instance; null reads 0.
 * @param b The band, from 0; one at or past the armed bands reads 0.
 * @return dB.
 * @pre none (null, or a band past the armed ones, reads 0).
 * @post `a-cut`: no reading above 0 dB.
 * @thread audio */
static inline float omx_debleed_instance_band_gain_db(const OmxDebleedInstance *s, uint32_t b) {
  const float g = s && b < s->bands ? (float)(20.0 * log10(s->g[b])) : 0.0f;
  OMX_POST(!(g > 1e-6f), "a-cut");
  return g;
}
#undef OMX_CONTRACT_STAGE

#endif /* OMX_DSP_FX_DEBLEED_INSTANCE_H */
