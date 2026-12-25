// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/**
 * @file amp_instance.h
 * @brief A guitar amp and its cabinet: preamp stages, a modelled tone stack, a sagging power amp and a short
 *        cabinet impulse response, per leg.
 *
 * Each leg runs, inside the shared oversampler at {@link OMX_AMP_INSTANCE_FACTOR}x:
 *   - AMP_PREAMP_STAGES preamp stages, each `gainDb / AMP_PREAMP_STAGES` of gain into the drive kernel's biased
 *     tube curve (omx_drive_sample, the SAME curve the drive stage runs; no second waveshaper) and a first-order
 *     coupling high-pass at AMP_COUPLING_HZ, the complement of omx_onepole;
 *   - the tone stack: the three-knob network of AMP_TONESTACK_R and AMP_TONESTACK_C, its third-order analog
 *     transfer function in closed form (omx_amp_tonestack_analog), discretised by the bilinear transform at the
 *     oversampled rate (omx_amp_tonestack_design);
 *   - presence, a high shelf (omx_eq_design) at AMP_PRESENCE_HZ;
 *   - the power amp: `masterDb` of drive into the drive kernel's soft curve with its ceiling `h`, `h·F(u/h)`,
 *     `h = 1/(1 + AMP_SAG_DEPTH·sag·env)` and `env` the envelope of the stage's own output (AMP_SAG_ATTACK_MS,
 *     AMP_SAG_RELEASE_MS): the supply sags under a loud note and the ceiling with it, while a quiet one passes at
 *     the same slope.
 * Then, at the base rate, the cabinet: a direct convolution with an impulse response of AMP_CAB_IR_MS that
 * omx_amp_cab_render() makes from the cabinet's declared sections (AMP_CABINET_MODELS) at init, and the mic's
 * position as an omx_tilt around AMP_REF_HZ. Every response is rendered here: no recorded IR is shipped.
 *
 * Levels are referred to AMP_REF_HZ: with `gainDb` 0, the knobs at 5 and `outputDb` 0 a quiet note there passes
 * at its level (the preamp's small-signal slope, the tone stack at noon and every cabinet are normalised to it).
 *
 * Console use: a channel insert on a guitar or bass DI. A bypass is the input, bit for bit, and moves no state.
 * LATENCY is the oversampler's round trip at its factor while engaged, 0 while bypassed. Nothing is allocated;
 * every word of state is in {@link OmxAmpInstance}.
 */
#ifndef OMX_DSP_FX_AMP_INSTANCE_H
#define OMX_DSP_FX_AMP_INSTANCE_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <omx-dsp/fx/drive.h>
#include <omx-dsp/fx/instance_io.h>
#include <omx-dsp/biquad.h>
#include <omx-dsp/laws.h>
#include <omx-dsp/denormal.h>
#include <omx-dsp/eq_design.h>
#include <omx-dsp/onepole.h>
#include <omx-dsp/oversampler.h>
#include <omx-dsp/param.h>
#include <omx-dsp/tilt.h>
#include <omx-dsp/units.h>
#include <omx-dsp/definitions.h>

/** @brief Audio legs in and out: TWO, a stereo pair; a mono guitar feeds one, the other runs on silence. */
#define OMX_AMP_INSTANCE_CHANNELS 2
/** @brief The oversampling factor the preamp, tone stack and power amp run at: the shared element's largest. */
#ifndef OMX_AMP_INSTANCE_FACTOR
#define OMX_AMP_INSTANCE_FACTOR OMX_OVS_MAX_FACTOR
#endif
/** @brief Base-rate frames per pass: every scratch buffer is an inline array of this length. */
#define OMX_AMP_INSTANCE_CHUNK 64u
/** @brief The longest impulse response, taps: AMP_CAB_IR_MS at the top rate, a whole number of 16-tap passes. */
#define OMX_AMP_INSTANCE_IR_MAX ((OMX_AMP_CAB_IR_MS * 192u + 15u) / 16u * 16u)
/** @brief The built-in cabinets: every `cabinet` id but `off`. */
#define OMX_AMP_INSTANCE_CABS (OMX_AMP_CABINETS_COUNT - 1u)
_Static_assert(OMX_AMP_CABINETS_OFF == 0, "the cabinet ids after off index the models");
_Static_assert(OMX_AMP_TONESTACK_R_COUNT == 4u && OMX_AMP_TONESTACK_C_COUNT == 3u, "the network's four resistors and three capacitors");

/** The tone stack's resistors, ohms: R1 treble, R2 bass, R3 mid, R4 slope (AMP_TONESTACK_R). */
static const double OMX_AMP_INSTANCE_R[OMX_AMP_TONESTACK_R_COUNT] = OMX_AMP_TONESTACK_R_INIT;
/** The tone stack's capacitors, nF: C1 treble, C2 bass, C3 mid (AMP_TONESTACK_C). */
static const double OMX_AMP_INSTANCE_C_NF[OMX_AMP_TONESTACK_C_COUNT] = OMX_AMP_TONESTACK_C_INIT;

/** @brief One cabinet's declared sections (AMP_CABINET_MODELS), Hz, Q and dB. */
struct omx_amp_cab_model {
  double hp_hz;   /**< the speaker's low resonance, a high-pass: its corner, Hz */
  double hp_q;    /**< the high-pass's Q */
  double peak_hz; /**< the cone's break-up, a bell: its centre, Hz */
  double peak_db; /**< the break-up bell's gain, dB */
  double peak_q;  /**< the break-up bell's Q */
  double dip_hz;  /**< the box, a bell: its centre, Hz */
  double dip_db;  /**< the box bell's gain, dB */
  double dip_q;   /**< the box bell's Q */
  double lp_hz;   /**< the speaker's high roll-off, two low-passes: their corner, Hz */
  double lp_q;    /**< the low-passes' Q */
};

/** The built-in cabinets, in the order of the `cabinet` ids after `off` (AMP_CABINET_MODELS). */
static const struct omx_amp_cab_model OMX_AMP_INSTANCE_CAB[OMX_AMP_INSTANCE_CABS] = {
    {(double)OMX_AMP_CABINET_MODELS_OPEN1X12_HP_HZ, (double)OMX_AMP_CABINET_MODELS_OPEN1X12_HP_Q,
     (double)OMX_AMP_CABINET_MODELS_OPEN1X12_PEAK_HZ, (double)OMX_AMP_CABINET_MODELS_OPEN1X12_PEAK_DB, (double)OMX_AMP_CABINET_MODELS_OPEN1X12_PEAK_Q,
     (double)OMX_AMP_CABINET_MODELS_OPEN1X12_DIP_HZ, (double)OMX_AMP_CABINET_MODELS_OPEN1X12_DIP_DB, (double)OMX_AMP_CABINET_MODELS_OPEN1X12_DIP_Q,
     (double)OMX_AMP_CABINET_MODELS_OPEN1X12_LP_HZ, (double)OMX_AMP_CABINET_MODELS_OPEN1X12_LP_Q},
    {(double)OMX_AMP_CABINET_MODELS_CLOSED2X12_HP_HZ, (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_HP_Q,
     (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_PEAK_HZ, (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_PEAK_DB, (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_PEAK_Q,
     (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_DIP_HZ, (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_DIP_DB, (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_DIP_Q,
     (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_LP_HZ, (double)OMX_AMP_CABINET_MODELS_CLOSED2X12_LP_Q},
    {(double)OMX_AMP_CABINET_MODELS_CLOSED4X12_HP_HZ, (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_HP_Q,
     (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_PEAK_HZ, (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_PEAK_DB, (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_PEAK_Q,
     (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_DIP_HZ, (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_DIP_DB, (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_DIP_Q,
     (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_LP_HZ, (double)OMX_AMP_CABINET_MODELS_CLOSED4X12_LP_Q},
    {(double)OMX_AMP_CABINET_MODELS_BASS1X15_HP_HZ, (double)OMX_AMP_CABINET_MODELS_BASS1X15_HP_Q,
     (double)OMX_AMP_CABINET_MODELS_BASS1X15_PEAK_HZ, (double)OMX_AMP_CABINET_MODELS_BASS1X15_PEAK_DB, (double)OMX_AMP_CABINET_MODELS_BASS1X15_PEAK_Q,
     (double)OMX_AMP_CABINET_MODELS_BASS1X15_DIP_HZ, (double)OMX_AMP_CABINET_MODELS_BASS1X15_DIP_DB, (double)OMX_AMP_CABINET_MODELS_BASS1X15_DIP_Q,
     (double)OMX_AMP_CABINET_MODELS_BASS1X15_LP_HZ, (double)OMX_AMP_CABINET_MODELS_BASS1X15_LP_Q}};

/** @brief The sections of a cabinet: the high-pass, the two bells, the low-pass twice. */
#define OMX_AMP_CAB_SECTIONS 5u

/** One leg's state: the oversampler, the preamp's couplings, the tone stack, presence, sag, the cabinet's ring
 * and the mic's tilt. */
struct omx_amp_leg {
  struct omx_oversampler os;                 /**< the leg's oversampler, at OMX_AMP_INSTANCE_FACTOR */
  float cpl[OMX_AMP_PREAMP_STAGES];          /**< each coupling high-pass's low-pass word (hp = x - lp) */
  double ts[3];                              /**< the tone stack's transposed direct-form state */
  double pres[4];                            /**< the presence shelf's history */
  float env;                                 /**< the sag's envelope of the power stage's output */
  double tilt[4];                            /**< the mic tilt's history */
  uint32_t w;                                /**< the ring's write position, 0 to ir_len - 1 */
  float ring[2u * OMX_AMP_INSTANCE_IR_MAX];  /**< the last ir_len inputs, written twice so a window is contiguous */
  float up[OMX_AMP_INSTANCE_CHUNK * OMX_AMP_INSTANCE_FACTOR]; /**< scratch: the chunk at the oversampled rate */
  float base[OMX_AMP_INSTANCE_CHUNK];        /**< scratch: the chunk back at the base rate */
};

/** @brief One instance: the two legs, the rendered cabinets and the resolved coefficients. */
typedef struct {
  /** The sample rate init bound the instance to, Hz. */
  float sr;
  /** The two legs. */
  struct omx_amp_leg leg[2];
  /** Each cabinet's impulse response, reversed and padded at its oldest end to ir_len taps. */
  float ir[OMX_AMP_INSTANCE_CABS][OMX_AMP_INSTANCE_IR_MAX];
  uint32_t ir_len;              /**< the padded length of every response at this rate, a multiple of 16 */
  struct omx_drive_bias bias;   /**< the tube curve's bias constants at AMP_STAGE_BIAS */
  float stage_gain;             /**< each preamp stage's gain, linear */
  float pre_gain;               /**< the preamp's small-signal slope undone, times the tone stack's noon loss */
  float cpl_pole;               /**< the coupling high-pass's pole at the oversampled rate */
  double ts_b[4];               /**< the tone stack's digital numerator, z⁰ to z⁻³ */
  double ts_a[4];               /**< the tone stack's digital denominator, a[0] = 1 */
  double pres_c[5];             /**< the presence shelf's section */
  float master;                 /**< the power stage's drive, linear */
  float sag_k;                  /**< AMP_SAG_DEPTH times the sag share */
  float att_pole;               /**< the sag envelope's attack pole at the oversampled rate */
  float rel_pole;               /**< the sag envelope's release pole at the oversampled rate */
  struct omx_tilt tilt;         /**< the mic's tilt */
  float out;                    /**< the output level, linear */
  int cab;                      /**< the cabinet id, 0 off */
  float knobs[5];               /**< treble, mid, bass, presence and mic the coefficients were last designed for */
  /** Non-zero while the effect is engaged, as the last resolve() set it; while zero, run() is the identity. */
  int enabled;
  /** Non-zero once init bound the instance to a usable rate; while zero, resolve() does nothing and run() is the identity. */
  int ready;
} OmxAmpInstance;

#define OMX_CONTRACT_STAGE "amp/tonestack-analog"
/**
 * The tone stack's analog transfer function, `H(s) = (b1·s + b2·s² + b3·s³)/(1 + a1·s + a2·s² + a3·s³)`, in closed
 * form for the network of AMP_TONESTACK_R and AMP_TONESTACK_C at pot rotations `t` (treble), `m` (mid) and `l`
 * (bass), each 0 to 1: the expressions of Yeh and Smith (DAFx 2006) for that network.
 * @param t The treble pot's rotation, 0 to 1.
 * @param m The mid pot's rotation, 0 to 1.
 * @param l The bass pot's rotation, 0 to 1.
 * @param b The numerator, `b[0]` (always 0) to `b[3]`, seconds to the power of the index.
 * @param a The denominator, `a[0]` (always 1) to `a[3]`.
 * @pre `pots-in-travel`: each rotation is inside [0, 1] (a knob's 0 to 10 times 0.1).
 * @post `a-normal-form`: `a[0]` is 1, `b[0]` is 0 and `a[1]`, a sum of R·C time constants, is above 0.
 * @thread audio
 */
static inline void omx_amp_tonestack_analog(double t, double m, double l, double b[4], double a[4]) {
  OMX_PRE(t >= 0.0 && t <= 1.0 && m >= 0.0 && m <= 1.0 && l >= 0.0 && l <= 1.0, "pots-in-travel");
  const double R1 = OMX_AMP_INSTANCE_R[0], R2 = OMX_AMP_INSTANCE_R[1], R3 = OMX_AMP_INSTANCE_R[2], R4 = OMX_AMP_INSTANCE_R[3];
  const double C1 = OMX_AMP_INSTANCE_C_NF[0] * 1e-9, C2 = OMX_AMP_INSTANCE_C_NF[1] * 1e-9, C3 = OMX_AMP_INSTANCE_C_NF[2] * 1e-9;
  const double m2 = m * m, C123 = C1 * C2 * C3;
  b[0] = 0.0;
  b[1] = t * C1 * R1 + m * C3 * R3 + l * (C1 * R2 + C2 * R2) + (C1 * R3 + C2 * R3);
  b[2] = t * (C1 * C2 * R1 * R4 + C1 * C3 * R1 * R4) - m2 * (C1 * C3 * R3 * R3 + C2 * C3 * R3 * R3) +
         m * (C1 * C3 * R1 * R3 + C1 * C3 * R3 * R3 + C2 * C3 * R3 * R3) +
         l * (C1 * C2 * R1 * R2 + C1 * C2 * R2 * R4 + C1 * C3 * R2 * R4) + l * m * (C1 * C3 * R2 * R3 + C2 * C3 * R2 * R3) +
         (C1 * C2 * R1 * R3 + C1 * C2 * R3 * R4 + C1 * C3 * R3 * R4);
  b[3] = l * m * C123 * (R1 * R2 * R3 + R2 * R3 * R4) - m2 * C123 * (R1 * R3 * R3 + R3 * R3 * R4) +
         m * C123 * (R1 * R3 * R3 + R3 * R3 * R4) + t * C123 * R1 * R3 * R4 - t * m * C123 * R1 * R3 * R4 +
         t * l * C123 * R1 * R2 * R4;
  a[0] = 1.0;
  a[1] = (C1 * R1 + C1 * R3 + C2 * R3 + C2 * R4 + C3 * R4) + m * C3 * R3 + l * (C1 * R2 + C2 * R2);
  a[2] = m * (C1 * C3 * R1 * R3 - C2 * C3 * R3 * R4 + C1 * C3 * R3 * R3 + C2 * C3 * R3 * R3) +
         l * m * (C1 * C3 * R2 * R3 + C2 * C3 * R2 * R3) - m2 * (C1 * C3 * R3 * R3 + C2 * C3 * R3 * R3) +
         l * (C1 * C2 * R2 * R4 + C1 * C2 * R1 * R2 + C1 * C3 * R2 * R4 + C2 * C3 * R2 * R4) +
         (C1 * C2 * R1 * R4 + C1 * C3 * R1 * R4 + C1 * C2 * R3 * R4 + C1 * C2 * R1 * R3 + C1 * C3 * R3 * R4 +
          C2 * C3 * R3 * R4);
  a[3] = l * m * C123 * (R1 * R2 * R3 + R2 * R3 * R4) - m2 * C123 * (R1 * R3 * R3 + R3 * R3 * R4) +
         m * C123 * (R3 * R3 * R4 + R1 * R3 * R3 - R1 * R3 * R4) + l * C123 * R1 * R2 * R4 + C123 * R1 * R3 * R4;
  OMX_POST(a[0] == 1.0 && b[0] == 0.0 && a[1] > 0.0, "a-normal-form");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/tonestack-magnitude"
/**
 * The analog tone stack's magnitude at `hz`, linear.
 * @param t The treble rotation, 0 to 1.
 * @param m The mid rotation, 0 to 1.
 * @param l The bass rotation, 0 to 1.
 * @param hz The frequency, Hz.
 * @return `|H(j·2π·hz)|`.
 * @pre `pots-in-travel`, each rotation inside [0, 1]; `hz-positive`, a finite frequency above 0.
 * @post `finite-magnitude`: the answer is finite and not negative.
 * @thread audio
 */
static inline double omx_amp_tonestack_magnitude(double t, double m, double l, double hz) {
  OMX_PRE(t >= 0.0 && t <= 1.0 && m >= 0.0 && m <= 1.0 && l >= 0.0 && l <= 1.0, "pots-in-travel");
  OMX_PRE(hz > 0.0 && hz - hz == 0.0, "hz-positive");
  double b[4], a[4];
  omx_amp_tonestack_analog(t, m, l, b, a);
  const double w = 2.0 * M_PI * hz, w2 = w * w;
  const double nr = -b[2] * w2, ni = b[1] * w - b[3] * w2 * w;
  const double dr = a[0] - a[2] * w2, di = a[1] * w - a[3] * w2 * w;
  const double mag = sqrt((nr * nr + ni * ni) / (dr * dr + di * di));
  OMX_POST(mag >= 0.0 && mag - mag == 0.0, "finite-magnitude");
  return mag;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/tonestack-design"
/**
 * The tone stack discretised at `fs` by the bilinear transform, `s = 2·fs·(1 − z⁻¹)/(1 + z⁻¹)`.
 * @param t The treble rotation, 0 to 1.
 * @param m The mid rotation, 0 to 1.
 * @param l The bass rotation, 0 to 1.
 * @param fs The rate it runs at, Hz.
 * @param B The numerator, z⁰ to z⁻³.
 * @param A The denominator, `A[0]` = 1.
 * @pre `pots-in-travel`, each rotation inside [0, 1]; `fs-positive`, a finite rate above 0.
 * @post `a-normal-form`: `A[0]` is 1 and every coefficient is finite.
 * @thread audio
 */
static inline void omx_amp_tonestack_design(double t, double m, double l, double fs, double B[4], double A[4]) {
  OMX_PRE(t >= 0.0 && t <= 1.0 && m >= 0.0 && m <= 1.0 && l >= 0.0 && l <= 1.0, "pots-in-travel");
  OMX_PRE(fs > 0.0 && fs - fs == 0.0, "fs-positive");
  static const double K[4][4] = {{1, 3, 3, 1}, {1, 1, -1, -1}, {1, -1, -1, 1}, {1, -3, 3, -1}};
  double b[4], a[4];
  omx_amp_tonestack_analog(t, m, l, b, a);
  const double c = 2.0 * fs;
  double ck = 1.0;
  for (int j = 0; j < 4; j++) B[j] = A[j] = 0.0;
  for (int k = 0; k < 4; k++, ck *= c)
    for (int j = 0; j < 4; j++) {
      B[j] += b[k] * ck * K[k][j];
      A[j] += a[k] * ck * K[k][j];
    }
  const double n = A[0];
  for (int j = 0; j < 4; j++) {
    B[j] /= n;
    A[j] /= n;
  }
  OMX_POST(A[0] == 1.0 && B[0] - B[0] == 0.0 && B[1] - B[1] == 0.0 && B[2] - B[2] == 0.0 && B[3] - B[3] == 0.0 &&
               A[1] - A[1] == 0.0 && A[2] - A[2] == 0.0 && A[3] - A[3] == 0.0,
           "a-normal-form");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/tonestack-tick"
/** One sample through the tone stack, transposed direct form, in double.
 * @param s The instance's coefficients.
 * @param z The leg's three words of state.
 * @param x The input.
 * @return The output.
 * @pre none (any sample and any state run the recursion; a non-finite one propagates, it is never refused here).
 * @post `finite-stays-finite`: a finite input over a finite state leaves the output and the state finite (the
 *       bilinear map of the passive network is stable).
 * @thread audio */
static inline double omx_amp_tonestack_tick(const OmxAmpInstance *s, double z[3], double x) {
  const int was_finite = x - x == 0.0 && z[0] - z[0] == 0.0 && z[1] - z[1] == 0.0 && z[2] - z[2] == 0.0;
  (void)was_finite; /* read by the POST alone, which a build without OMX_CONTRACTS compiles out */
  const double y = s->ts_b[0] * x + z[0];
  z[0] = s->ts_b[1] * x - s->ts_a[1] * y + z[1];
  z[1] = s->ts_b[2] * x - s->ts_a[2] * y + z[2];
  z[2] = s->ts_b[3] * x - s->ts_a[3] * y;
  OMX_POST(!was_finite || (y - y == 0.0 && z[0] - z[0] == 0.0 && z[1] - z[1] == 0.0 && z[2] - z[2] == 0.0),
           "finite-stays-finite");
  return y;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/cab-sections"
/**
 * A cabinet's sections designed at `sr`: the high-pass, the bell, the dip and the low-pass twice.
 * @param cab A cabinet id, 1 to OMX_AMP_INSTANCE_CABS.
 * @param sr The rate, Hz.
 * @param c The OMX_AMP_CAB_SECTIONS sections.
 * @pre `cab-in-ids`, a cabinet 1 to OMX_AMP_INSTANCE_CABS (0, no cabinet, has no sections); `sr-positive`.
 * @post `low-pass-twice`: the fifth section is the fourth, word for word.
 * @thread control
 */
static inline void omx_amp_cab_sections(int cab, double sr, double c[OMX_AMP_CAB_SECTIONS][5]) {
  OMX_PRE(cab >= 1 && cab <= (int)OMX_AMP_INSTANCE_CABS, "cab-in-ids");
  OMX_PRE(sr > 0.0 && sr - sr == 0.0, "sr-positive");
  const struct omx_amp_cab_model *m = &OMX_AMP_INSTANCE_CAB[cab - 1];
  omx_eq_design(OMX_EQ_HIGHPASS, m->hp_hz, m->hp_q, 0.0, sr, c[0]);
  omx_eq_design(OMX_EQ_PEAKING, m->peak_hz, m->peak_q, m->peak_db, sr, c[1]);
  omx_eq_design(OMX_EQ_PEAKING, m->dip_hz, m->dip_q, m->dip_db, sr, c[2]);
  omx_eq_design(OMX_EQ_LOWPASS, m->lp_hz, m->lp_q, 0.0, sr, c[3]);
  memcpy(c[4], c[3], sizeof c[3]);
  OMX_POST(memcmp(c[4], c[3], sizeof c[3]) == 0, "low-pass-twice");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/cab-render"
/**
 * Render one cabinet's impulse response at `sr`: AMP_CAB_IR_MS of the impulse through its sections, the last
 * AMP_CAB_FADE_SHARE of it under a half-Hann fade, scaled to 0 dB at AMP_REF_HZ.
 * @param cab A cabinet id, 1 to OMX_AMP_INSTANCE_CABS.
 * @param sr The rate, Hz.
 * @param h The response, oldest tap first; at least `lrint(AMP_CAB_IR_MS·sr/1000)` taps.
 * @return The taps written.
 * @pre `cab-in-ids`, a cabinet 1 to OMX_AMP_INSTANCE_CABS; `sr-positive`; `a-response`, `h` not null.
 * @post `taps-fit`: between 1 and OMX_AMP_INSTANCE_IR_MAX taps, scaled by a finite gain.
 * @thread control
 */
static inline uint32_t omx_amp_cab_render(int cab, float sr, float *h) {
  OMX_PRE(cab >= 1 && cab <= (int)OMX_AMP_INSTANCE_CABS, "cab-in-ids");
  OMX_PRE(sr > 0.0f && sr - sr == 0.0f, "sr-positive");
  OMX_PRE(h != NULL, "a-response");
  double c[OMX_AMP_CAB_SECTIONS][5], st[OMX_AMP_CAB_SECTIONS][2], tmp[OMX_AMP_INSTANCE_IR_MAX];
  omx_amp_cab_sections(cab, (double)sr, c);
  memset(st, 0, sizeof st);
  const uint32_t n = (uint32_t)lrint((double)OMX_AMP_CAB_IR_MS * 0.001 * (double)sr);
  const uint32_t fade = (uint32_t)lrint((double)n * OMX_AMP_CAB_FADE_SHARE_DOUBLE);
  double re = 0.0, im = 0.0;
  const double wr = 2.0 * M_PI * (double)OMX_AMP_REF_HZ / (double)sr;
  for (uint32_t i = 0; i < n; i++) {
    double v = i == 0 ? 1.0 : 0.0;
    for (uint32_t k = 0; k < OMX_AMP_CAB_SECTIONS; k++) v = omx_biquad_tdf2_d(v, c[k], st[k]);
    if (i >= n - fade) v *= 0.5 * (1.0 + cos(M_PI * (double)(i - (n - fade)) / (double)fade));
    tmp[i] = v;
    re += v * cos(wr * (double)i);
    im -= v * sin(wr * (double)i);
  }
  const double g = 1.0 / sqrt(re * re + im * im);
  for (uint32_t i = 0; i < n; i++) h[i] = (float)(tmp[i] * g);
  OMX_POST(n >= 1u && n <= OMX_AMP_INSTANCE_IR_MAX && g - g == 0.0, "taps-fit");
  return n;
}
#undef OMX_CONTRACT_STAGE

static inline void omx_amp_instance_resolve(OmxAmpInstance *s, int bypass, float gain_db, float bass, float mid,
                                            float treble, float presence, float sag_pct, float master_db, int cabinet,
                                            float mic_pct, float output_db);

#define OMX_CONTRACT_STAGE "amp/instance-clear"
/** Clear every leg's signal state: the oversamplers, couplings, filters, envelope and the cabinet's ring.
 * @param s The instance.
 * @pre `an-instance`: `s` is not null (init and resolve call it on their bound instance).
 * @post `legs-silent`: every leg's envelope is 0 and its ring starts at 0.
 * @thread audio */
static inline void omx_amp_instance_clear(OmxAmpInstance *s) {
  OMX_PRE(s != NULL, "an-instance");
  for (int k = 0; k < 2; k++) {
    struct omx_amp_leg *g = &s->leg[k];
    omx_oversampler_init(&g->os, OMX_AMP_INSTANCE_FACTOR);
    memset(g->cpl, 0, sizeof g->cpl);
    memset(g->ts, 0, sizeof g->ts);
    memset(g->pres, 0, sizeof g->pres);
    memset(g->tilt, 0, sizeof g->tilt);
    memset(g->ring, 0, sizeof g->ring);
    g->env = 0.0f;
    g->w = 0u;
  }
  OMX_POST(s->leg[0].env == 0.0f && s->leg[1].env == 0.0f && s->leg[0].w == 0u && s->leg[1].w == 0u, "legs-silent");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/instance-init"
/** Bind an instance to its rate and render the cabinets there. Returns 1 when usable, 0 when not: the rate
 * must be one of the oracle set. It comes up engaged at its declared defaults. Allocates nothing.
 * @param s The instance; every word of it is written.
 * @param sr The sample rate, Hz, one of the oracle set.
 * @return 1 when usable, 0 when not: a rate the console does not declare (the oracle set, 32 to 192 kHz) is refused, `ready` stays clear and run() is the identity.
 * @pre none (a null instance or any rate has its answer: a refusal, never undefined).
 * @post `refused-not-ready`: a refusal leaves `ready` clear; `ready-with-its-cabinets`: a usable instance is ready,
 *       engaged, its responses a multiple of 16 taps inside OMX_AMP_INSTANCE_IR_MAX.
 * @thread control */
static inline int omx_amp_instance_init(OmxAmpInstance *s, float sr) {
  if (!omx_instance_bind(s, sizeof(*s), sr)) {
    OMX_POST(!s || !s->ready, "refused-not-ready");
    return 0;
  }
  s->sr = sr;
  const double fo = (double)sr * OMX_AMP_INSTANCE_FACTOR;
  s->bias = omx_drive_bias_for(OMX_DRIVE_TUBE, OMX_AMP_STAGE_BIAS);
  /* the tube curve's slope at the bias, u/(1+|u|)' = 1/(1+|u|)^2, through the bias's scale */
  const double slope = (double)s->bias.inv / ((1.0 + (double)s->bias.b) * (1.0 + (double)s->bias.b));
  const double noon = omx_amp_tonestack_magnitude(0.5, 0.5, 0.5, (double)OMX_AMP_REF_HZ);
  s->pre_gain = (float)(1.0 / (pow(slope, (double)OMX_AMP_PREAMP_STAGES) * noon));
  s->cpl_pole = (float)exp(-2.0 * M_PI * (double)OMX_AMP_COUPLING_HZ / fo);
  /* omx_pole_from_time_ms's law, exp(-1/(tau fs)), at the oversampled rate, which is no declared rate */
  s->att_pole = (float)exp(-1.0 / ((double)OMX_AMP_SAG_ATTACK_MS * 0.001 * fo));
  s->rel_pole = (float)exp(-1.0 / ((double)OMX_AMP_SAG_RELEASE_MS * 0.001 * fo));
  float h[OMX_AMP_INSTANCE_IR_MAX];
  uint32_t n = 0u;
  for (int c = 1; c <= (int)OMX_AMP_INSTANCE_CABS; c++) {
    n = omx_amp_cab_render(c, sr, h);
    s->ir_len = (n + 15u) / 16u * 16u;
    float *r = s->ir[c - 1];
    memset(r, 0, sizeof s->ir[0]);
    for (uint32_t i = 0; i < n; i++) r[s->ir_len - 1u - i] = h[i];
  }
  for (int k = 0; k < 5; k++) s->knobs[k] = -1.0f; /* forces the first design */
  omx_amp_instance_clear(s);
  s->ready = 1;
  omx_amp_instance_resolve(s, 0, (float)OMX_AMP_GAIN_DB_RANGE_DEFAULT, (float)OMX_AMP_BASS_RANGE_DEFAULT,
                           (float)OMX_AMP_MID_RANGE_DEFAULT, (float)OMX_AMP_TREBLE_RANGE_DEFAULT,
                           (float)OMX_AMP_PRESENCE_RANGE_DEFAULT, (float)OMX_AMP_SAG_PCT_RANGE_DEFAULT,
                           (float)OMX_AMP_MASTER_DB_RANGE_DEFAULT, (int)OMX_AMP_CABINETS_DEFAULT,
                           (float)OMX_AMP_MIC_PCT_RANGE_DEFAULT, (float)OMX_AMP_OUTPUT_DB_RANGE_DEFAULT);
  OMX_POST(s->ready && s->enabled && s->ir_len % 16u == 0u && s->ir_len >= 16u && s->ir_len <= OMX_AMP_INSTANCE_IR_MAX,
           "ready-with-its-cabinets");
  return 1;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/instance-resolve"
/**
 * Resolve the host's control values for one cycle. `bypass` non-zero makes run() the identity. The arguments
 * are the amp kernel's contract controls in their declared order, each clamped into its travel, a non-finite
 * one reading as its default, a cabinet outside the ids reading as the default. The tone stack, presence and
 * tilt are redesigned only when their knob moved. The engage edge clears every leg's state.
 * @param s The instance; null or not ready leaves it as it is.
 * @param bypass Non-zero makes run() the identity.
 * @param gain_db gainDb, 0 to 48 dB, default 18: the preamp's gain, shared by its stages.
 * @param bass bass, 0 to 10, default 5: the tone stack's bass knob.
 * @param mid mid, 0 to 10, default 5: the tone stack's mid knob.
 * @param treble treble, 0 to 10, default 5: the tone stack's treble knob.
 * @param presence presence, 0 to 10, default 5: the presence shelf, flat at 5.
 * @param sag_pct sagPct, 0 to 100 \%, default 30: how far the supply sags.
 * @param master_db masterDb, 0 to 24 dB, default 6: the power stage's drive.
 * @param cabinet cabinet, an AMP_CABINETS id, default closed2x12; 0 is no cabinet.
 * @param mic_pct micPct, 0 to 100 \%, default 25: the mic from the cone's centre to its edge.
 * @param output_db outputDb, -24 to 12 dB, default 0: the level out.
 * @pre none (a null or not-ready instance is left as it is; every word, a hostile one too, lands inside its travel).
 * @post `gains-finite`: every resolved gain is finite and positive; `cabinet-in-ids`.
 * @thread audio
 */
static inline void omx_amp_instance_resolve(OmxAmpInstance *s, int bypass, float gain_db, float bass, float mid,
                                            float treble, float presence, float sag_pct, float master_db, int cabinet,
                                            float mic_pct, float output_db) {
  if (!s || !s->ready) return;
  const float gd = omx_clamp_or(gain_db, (float)OMX_AMP_GAIN_DB_RANGE_MIN, (float)OMX_AMP_GAIN_DB_RANGE_MAX,
                                (float)OMX_AMP_GAIN_DB_RANGE_DEFAULT);
  const float bs = omx_clamp_or(bass, (float)OMX_AMP_BASS_RANGE_MIN, (float)OMX_AMP_BASS_RANGE_MAX,
                                (float)OMX_AMP_BASS_RANGE_DEFAULT);
  const float md = omx_clamp_or(mid, (float)OMX_AMP_MID_RANGE_MIN, (float)OMX_AMP_MID_RANGE_MAX,
                                (float)OMX_AMP_MID_RANGE_DEFAULT);
  const float tb = omx_clamp_or(treble, (float)OMX_AMP_TREBLE_RANGE_MIN, (float)OMX_AMP_TREBLE_RANGE_MAX,
                                (float)OMX_AMP_TREBLE_RANGE_DEFAULT);
  const float pr = omx_clamp_or(presence, (float)OMX_AMP_PRESENCE_RANGE_MIN, (float)OMX_AMP_PRESENCE_RANGE_MAX,
                                (float)OMX_AMP_PRESENCE_RANGE_DEFAULT);
  const float sg = omx_clamp_or(sag_pct, (float)OMX_AMP_SAG_PCT_RANGE_MIN, (float)OMX_AMP_SAG_PCT_RANGE_MAX,
                                (float)OMX_AMP_SAG_PCT_RANGE_DEFAULT);
  const float ms = omx_clamp_or(master_db, (float)OMX_AMP_MASTER_DB_RANGE_MIN, (float)OMX_AMP_MASTER_DB_RANGE_MAX,
                                (float)OMX_AMP_MASTER_DB_RANGE_DEFAULT);
  const int cab = cabinet >= 0 && cabinet < (int)OMX_AMP_CABINETS_COUNT ? cabinet : (int)OMX_AMP_CABINETS_DEFAULT;
  const float mc = omx_clamp_or(mic_pct, (float)OMX_AMP_MIC_PCT_RANGE_MIN, (float)OMX_AMP_MIC_PCT_RANGE_MAX,
                                (float)OMX_AMP_MIC_PCT_RANGE_DEFAULT);
  const float ot = omx_clamp_or(output_db, (float)OMX_AMP_OUTPUT_DB_RANGE_MIN, (float)OMX_AMP_OUTPUT_DB_RANGE_MAX,
                                (float)OMX_AMP_OUTPUT_DB_RANGE_DEFAULT);
  const double fo = (double)s->sr * OMX_AMP_INSTANCE_FACTOR;
  if (tb != s->knobs[0] || md != s->knobs[1] || bs != s->knobs[2]) {
    omx_amp_tonestack_design((double)tb * 0.1, (double)md * 0.1, (double)bs * 0.1, fo, s->ts_b, s->ts_a);
    s->knobs[0] = tb;
    s->knobs[1] = md;
    s->knobs[2] = bs;
  }
  if (pr != s->knobs[3]) {
    omx_eq_design(OMX_EQ_HIGHSHELF, (double)OMX_AMP_PRESENCE_HZ, M_SQRT1_2,
                  ((double)pr - 5.0) * OMX_AMP_PRESENCE_DB_PER_STEP_DOUBLE, fo, s->pres_c);
    s->knobs[3] = pr;
  }
  if (mc != s->knobs[4]) {
    omx_tilt_design(&s->tilt, omx_tilt_a_of_slope(-(double)OMX_AMP_MIC_TILT_DB_PER_OCT * (double)mc * 0.01),
                    (double)OMX_AMP_REF_HZ, (double)s->sr);
    s->knobs[4] = mc;
  }
  s->stage_gain = omx_db_to_lin(gd / (float)OMX_AMP_PREAMP_STAGES);
  s->master = omx_db_to_lin(ms);
  s->sag_k = (float)OMX_AMP_SAG_DEPTH * sg * 0.01f;
  s->cab = cab;
  s->out = omx_db_to_lin(ot);
  const int was = s->enabled;
  s->enabled = !bypass;
  if (s->enabled && !was) omx_amp_instance_clear(s);
  OMX_POST(s->stage_gain > 0.0f && s->master > 0.0f && s->out > 0.0f && s->stage_gain - s->stage_gain == 0.0f &&
               s->master - s->master == 0.0f && s->out - s->out == 0.0f,
           "gains-finite");
  OMX_POST(s->cab >= 0 && s->cab < (int)OMX_AMP_CABINETS_COUNT, "cabinet-in-ids");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/tick"
/** One oversampled sample through the preamp, tone stack, presence and power stage. RT-safe.
 * @param s The instance.
 * @param g The leg.
 * @param x The sample at the oversampled rate.
 * @return The power stage's output.
 * @pre none (any sample runs; a non-finite one propagates, it is never refused per sample).
 * @post `bounded-by-the-supply`: the output is inside [-1, 1] (a sagged supply times tanh) and the sag's envelope
 *       is not negative; a NaN is not bounded and not refused here (run's `finite-out` names it).
 * @thread audio */
static inline float omx_amp_tick(const OmxAmpInstance *s, struct omx_amp_leg *g, float x) {
  float v = x;
  for (uint32_t k = 0; k < OMX_AMP_PREAMP_STAGES; k++) {
    v = omx_drive_sample(OMX_DRIVE_TUBE, s->stage_gain * v, &s->bias);
    v = v - omx_onepole_flush(&g->cpl[k], v, s->cpl_pole);
  }
  double t = omx_amp_tonestack_tick(s, g->ts, (double)(s->pre_gain * v));
  t = omx_biquad_tdf2_d(t, s->pres_c, g->pres);
  const float h = 1.0f / (1.0f + s->sag_k * g->env);
  const float y = h * omx_drive_shape(OMX_DRIVE_SOFT, s->master * (float)t / h);
  const float a = fabsf(y);
  omx_onepole_flush(&g->env, a, a > g->env ? s->att_pole : s->rel_pole);
  OMX_POST(!(fabsf(y) > 1.0f) && !(g->env < 0.0f), "bounded-by-the-supply");
  return y;
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/cab-tick"
/** The cabinet's convolution, one sample: `x` written into the ring, the response's dot with the last ir_len
 * inputs, four lanes of four in a fixed order (the same sum at every block cut). RT-safe.
 * @param s The instance.
 * @param g The leg.
 * @param x The input sample.
 * @return The cabinet's output.
 * @pre `a-cabinet`: a cabinet is chosen (1 to OMX_AMP_INSTANCE_CABS) and the response length is a multiple of 16
 *      inside OMX_AMP_INSTANCE_IR_MAX, with the ring position inside it.
 * @post `ring-position-inside`: the next write position is inside the response length.
 * @thread audio */
static inline float omx_amp_cab_tick(const OmxAmpInstance *s, struct omx_amp_leg *g, float x) {
  const uint32_t L = s->ir_len;
  OMX_PRE(s->cab >= 1 && s->cab <= (int)OMX_AMP_INSTANCE_CABS && L >= 16u && L % 16u == 0u &&
              L <= OMX_AMP_INSTANCE_IR_MAX && g->w < L,
          "a-cabinet");
  g->ring[g->w] = x;
  g->ring[g->w + L] = x;
  const float *win = g->ring + g->w + 1u, *h = s->ir[s->cab - 1];
  omx_f32x4 acc[4] = {{0}, {0}, {0}, {0}};
  for (uint32_t j = 0; j < L; j += 16u)
    for (uint32_t v = 0; v < 4u; v++) acc[v] += omx_f32x4_load(h + j + 4u * v) * omx_f32x4_load(win + j + 4u * v);
  const omx_f32x4 s4 = (acc[0] + acc[1]) + (acc[2] + acc[3]);
  g->w = g->w + 1u == L ? 0u : g->w + 1u;
  OMX_POST(g->w < L, "ring-position-inside");
  return (s4[0] + s4[1]) + (s4[2] + s4[3]);
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/process"
/** Both legs of a block through the amp and its cabinet, in place, in chunks of OMX_AMP_INSTANCE_CHUNK. RT-safe.
 * @param s The instance, ready and engaged.
 * @param l The left leg, `n` frames, overwritten.
 * @param r The right leg, `n` frames, overwritten.
 * @param n The block length, frames.
 * @pre `ready-engaged`: the instance is ready and engaged, both legs given (run() calls it only then).
 * @post `ring-positions-inside`: both legs' ring positions are inside the response length.
 * @thread audio */
static inline void omx_amp_process(OmxAmpInstance *s, float *l, float *r, uint32_t n) {
  OMX_PRE(s && s->ready && s->enabled && l && r, "ready-engaged");
  for (uint32_t o = 0; o < n; o += OMX_AMP_INSTANCE_CHUNK) {
    const uint32_t c = n - o < OMX_AMP_INSTANCE_CHUNK ? n - o : OMX_AMP_INSTANCE_CHUNK;
    for (int k = 0; k < 2; k++) {
      struct omx_amp_leg *g = &s->leg[k];
      float *x = (k ? r : l) + o;
      omx_oversampler_up(&g->os, x, c, g->up);
      for (uint32_t i = 0; i < c * OMX_AMP_INSTANCE_FACTOR; i++) g->up[i] = omx_amp_tick(s, g, g->up[i]);
      omx_oversampler_down(&g->os, g->up, c, g->base);
      for (uint32_t i = 0; i < c; i++) {
        float v = g->base[i];
        if (s->cab) v = omx_tilt_tick(&s->tilt, omx_amp_cab_tick(s, g, v), g->tilt);
        x[i] = s->out * v;
      }
    }
  }
  OMX_POST(s->leg[0].w < s->ir_len && s->leg[1].w < s->ir_len, "ring-positions-inside");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/instance-run"
/**
 * THE AUDIO CALLBACK'S WHOLE SHARE: each leg through the amp and its cabinet, in to out. `in_*` and `out_*` may
 * alias. Not ready or bypassed is the identity and moves no state.
 * @param s The instance; null, not ready or bypassed leaves `out_*` holding `in_*`.
 * @param in_l The left input, `n` frames.
 * @param in_r The right input, `n` frames.
 * @param out_l The left output, `n` frames, may be `in_l`.
 * @param out_r The right output, `n` frames, may be `in_r`.
 * @param n The block length, frames; a null port or 0 touches nothing.
 * @pre none (any float word may come in: while the face is not bypassed, one that no sound can be counts as 0).
 * @post `finite-out`: while the face is not bypassed, both output legs are finite.
 * @thread audio
 */
static inline void omx_amp_instance_run(OmxAmpInstance *s, const float *in_l, const float *in_r, float *out_l,
                                        float *out_r, uint32_t n) {
  if (!omx_instance_through_engaged(in_l, in_r, out_l, out_r, n, s && s->ready && s->enabled)) return;
  omx_amp_process(s, out_l, out_r, n);
  OMX_POST(omx_block_pair_finite(out_l, out_r, n), "finite-out");
}
#undef OMX_CONTRACT_STAGE

#define OMX_CONTRACT_STAGE "amp/instance-latency"
/** The frames of latency the instance introduces: the oversampler's round trip while engaged.
 * @param s The instance.
 * @return omx_oversampler_latency_for(OMX_AMP_INSTANCE_FACTOR) while engaged; 0 while bypassed, not ready or null.
 * @pre none (a null, not-ready or bypassed instance reads 0).
 * @post `zero-unless-engaged`: 0 unless the instance is ready and engaged.
 * @thread audio */
static inline uint32_t omx_amp_instance_latency(const OmxAmpInstance *s) {
  const int engaged = s && s->ready && s->enabled;
  const uint32_t frames = engaged ? omx_oversampler_latency_for(OMX_AMP_INSTANCE_FACTOR) : 0u;
  OMX_POST(engaged || frames == 0u, "zero-unless-engaged");
  return frames;
}
#undef OMX_CONTRACT_STAGE

#endif /* OMX_DSP_FX_AMP_INSTANCE_H */
