// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
//
// The guitar amp (fx/amp_instance.h) at each of the nine oracle rates. Every level is a Goertzel reading at a
// tone, every ratio a pair of runs that differ in ONE control, so the stages the control does not touch cancel:
//   A  a bypass is the input, bit for bit, and moves no state; a rate outside the set is refused; the latency is the
//      oversampler's 72 frames engaged and 0 bypassed;
//   B  unity at the reference: gainDb 0, the knobs at 5, outputDb 0, a quiet 1 kHz tone comes out at its level,
//      with no cabinet and with each one (0.05 dB);
//   C  the tone stack's closed form is the network's: |H(jw)| against a nodal solve of the circuit (the values written
//      out here), 27 knob settings, eight frequencies (0.001 dB); the digital coefficients are its bilinear map;
//   D  the tone stack running: the level of five quiet tones at a knob setting against noon is the model's ratio
//      at the bilinear-warped frequency, eight settings (bass, mid and treble each alone and together) (0.05 dB);
//   E  presence: the ratio to presence 5 is a high shelf at 3500 Hz, 1.2 dB per step (0.02 dB), flat at 200 Hz;
//   F  gainDb, masterDb and outputDb: a quiet tone moves by exactly the dB asked (0.02 dB); sag leaves it alone;
//   G  the preamp's bias: a crunch tone carries H2 (even harmonics) above -45 dBc; the distortion grows with gainDb;
//   H  aliasing: a crunch tone (gain 24, master 6, 660 Hz at 48 kHz) on an exact bin puts less than -45 dB of its
//      power off its harmonics with no cabinet and less than -80 dB through one (the 4x oversampler; at 1x, -31 and
//      -42 dB measured);
//   I  sag: with 0 a long loud tone is as loud late as early; at 100 it is at least 1 dB down late and its envelope
//      falls with the 120 ms release once the tone stops (5 %);
//   J  each cabinet: its rendered response against its declared sections (written out here) from 200 Hz to 8 kHz
//      (0.5 dB), 0 dB at 1 kHz, the -3 dB corner within 2 % of the one at 48 kHz; a quiet tone through it against
//      no cabinet is that response (0.05 dB);
//   K  the mic: at 100 % against 0 % the tilt is -3 dB per octave around 1 kHz (0.02 dB);
//   L  one run cut into blocks of 1, 37, 64, 1024 is the same output, bit for bit; the engage edge clears the old
//      state; hostile words land inside the travels; the ledger is clean; nothing allocates.
#define OMX_CONTRACT_STORAGE 1
#include <omx-dsp/fx/amp_instance.h>
#include <omx-dsp/magnitude.h>

#include "instance_oracle.h"
#include "instance_no_alloc.h"

#include <complex.h>

#define MAXN 400000u
static float g_l[MAXN], g_r[MAXN], g_ol[MAXN], g_or[MAXN], g_xl[MAXN], g_xr[MAXN];
static OmxAmpInstance g_s, g_t;

/* the declared values, written out: a moved declaration turns an arm red */
static const double TS_R[4] = {250e3, 1e6, 25e3, 56e3}, TS_C[3] = {250e-12, 20e-9, 20e-9};
#define REF_HZ 1000.0
#define PRES_HZ 3500.0
#define PRES_DB_STEP 1.2
#define MIC_DB_OCT 3.0
#define IR_MS 20.0
static const double CAB[4][10] = {
    {90, 0.9, 2200, 4, 1.4, 500, -3, 1.2, 5500, 0.7},
    {80, 1.2, 2500, 3, 1.2, 700, -2, 1.0, 5000, 0.75},
    {75, 1.5, 3000, 4, 1.5, 600, -4, 1.0, 4500, 0.8},
    {45, 1.0, 1200, 2, 1.0, 400, -3, 0.9, 3500, 0.7},
};

struct knobs {
  float gain, bass, mid, treble, presence, sag, master;
  int cab;
  float mic, out;
};
static const struct knobs FLAT = {0, 5, 5, 5, 5, 0, 0, 0, 0, 0};

static void resolve(OmxAmpInstance *s, struct knobs k) {
  omx_amp_instance_resolve(s, 0, k.gain, k.bass, k.mid, k.treble, k.presence, k.sag, k.master, k.cab, k.mic, k.out);
}

static void arun(OmxAmpInstance *s, const float *l, const float *r, float *ol, float *orr, uint32_t n) {
  for (uint32_t o = 0; o < n; o += 4096u) {
    omx_amp_instance_run(s, l + o, r + o, ol + o, orr + o, n - o < 4096u ? n - o : 4096u);
    drain();
  }
}

/* the amplitude of the tone at hz in x[from, from + n) */
static double goertzel(const float *x, uint32_t from, uint32_t n, double hz) {
  const double w = 2.0 * M_PI * hz / (double)g_sr;
  double complex a = 0.0;
  for (uint32_t i = 0; i < n; i++) a += (double)x[from + i] * cexp(-I * w * (double)i);
  return 2.0 * cabs(a) / (double)n;
}

#define NT 5
static const double TONES[NT] = {100.0, 250.0, 640.0, 1600.0, 4000.0};
#define AMP_Q 1e-4
/* a fresh instance at k, the quiet multitone through it, and each tone's level, dB: 0.5 s to settle, 0.2 s read */
static void levels(struct knobs k, const double *hz, int nt, double *db) {
  const uint32_t settle = (uint32_t)(0.5f * g_sr), n = (uint32_t)(0.2f * g_sr), all = settle + n;
  for (uint32_t i = 0; i < all; i++) {
    double v = 0.0;
    for (int t = 0; t < nt; t++) v += AMP_Q * sin(2.0 * M_PI * hz[t] * (double)i / (double)g_sr);
    g_l[i] = g_r[i] = (float)v;
  }
  omx_amp_instance_init(&g_s, g_sr);
  resolve(&g_s, k);
  arun(&g_s, g_l, g_r, g_ol, g_or, all);
  for (int t = 0; t < nt; t++) db[t] = 20.0 * log10(goertzel(g_ol, settle, n, hz[t]) / AMP_Q);
}

static void arm_identity(void) {
  g_arm = "A";
  ok(omx_amp_instance_init(&g_s, 11025.0f) == 0, "a rate outside the oracle set is refused", 1, 0);
  const uint32_t n = 4096u;
  stimulus(g_l, g_r, n, 0x1111u, 512u);
  omx_amp_instance_init(&g_s, g_sr);
  ok(omx_amp_instance_latency(&g_s) == 72u, "the latency engaged is the oversampler's round trip", omx_amp_instance_latency(&g_s), 72);
  arun(&g_s, g_l, g_r, g_ol, g_or, n);
  omx_amp_instance_resolve(&g_s, 1, 18, 5, 5, 5, 5, 30, 6, 2, 25, 0);
  ok(omx_amp_instance_latency(&g_s) == 0u, "the latency bypassed is 0", omx_amp_instance_latency(&g_s), 0);
  memcpy(&g_t, &g_s, sizeof g_s);
  arun(&g_s, g_l, g_r, g_ol, g_or, n);
  ok(memcmp(g_ol, g_l, n * sizeof(float)) == 0 && memcmp(g_or, g_r, n * sizeof(float)) == 0, "a bypass is the input", 1, 0);
  ok(memcmp(&g_t, &g_s, sizeof g_s) == 0, "a bypass moves no state", 1, 0);
  clean();
}

static void arm_unity(void) {
  g_arm = "B";
  static const double F[1] = {REF_HZ};
  for (int c = 0; c < (int)OMX_AMP_CABINETS_COUNT; c++) {
    struct knobs k = FLAT;
    k.cab = c;
    k.mic = 60.0f;
    double db;
    levels(k, F, 1, &db);
    ok(fabs(db) < 0.05, "a quiet note at the reference passes at its level", db, c);
  }
  clean();
}

/* the network solved at s by nodes: T (C1's far end), W (the treble wiper, the output), U, X, M (the mid pot's top),
 * P (its wiper); the input at 1 V */
static double complex nodal(double t, double m, double l, double complex s) {
  enum { T, W, U, X, M, P, N, VIN = 100, GND = 101 };
  double complex G[N][N + 1];
  memset(G, 0, sizeof G);
  const double eps = 1e-3;
#define EL(a, b, y)                                                                                                    \
  do {                                                                                                                 \
    const int n1_[2] = {a, b}, n2_[2] = {b, a};                                                                        \
    for (int q_ = 0; q_ < 2; q_++) {                                                                                   \
      const int p_ = n1_[q_], o_ = n2_[q_];                                                                            \
      if (p_ >= N) continue;                                                                                           \
      G[p_][p_] += (y);                                                                                                \
      if (o_ < N) G[p_][o_] -= (y);                                                                                    \
      else if (o_ == VIN) G[p_][N] += (y);                                                                             \
    }                                                                                                                  \
  } while (0)
#define RES(r) (1.0 / fmax((r), eps))
  EL(VIN, T, s * TS_C[0]);
  EL(T, W, RES((1.0 - t) * TS_R[0]));
  EL(W, U, RES(t * TS_R[0]));
  EL(VIN, X, RES(TS_R[3]));
  EL(X, U, s * TS_C[1]);
  EL(X, P, s * TS_C[2]);
  EL(U, M, RES(l * TS_R[1]));
  EL(M, P, RES((1.0 - m) * TS_R[2]));
  EL(P, GND, RES(m * TS_R[2]));
#undef EL
#undef RES
  for (int c = 0; c < N; c++) {
    int piv = c;
    for (int r = c + 1; r < N; r++)
      if (cabs(G[r][c]) > cabs(G[piv][c])) piv = r;
    for (int k = 0; k <= N; k++) {
      const double complex tmp = G[c][k];
      G[c][k] = G[piv][k];
      G[piv][k] = tmp;
    }
    for (int r = 0; r < N; r++)
      if (r != c) {
        const double complex f = G[r][c] / G[c][c];
        for (int k = c; k <= N; k++) G[r][k] -= f * G[c][k];
      }
  }
  return G[W][N] / G[W][W];
}

static void arm_model(void) {
  g_arm = "C";
  static const double K[3] = {0.0, 0.35, 1.0}, F[8] = {20, 80, 200, 500, 1000, 2500, 6000, 15000};
  double worst = 0.0;
  for (int a = 0; a < 3; a++)
    for (int b = 0; b < 3; b++)
      for (int c = 0; c < 3; c++)
        for (int f = 0; f < 8; f++) {
          const double got = 20.0 * log10(omx_amp_tonestack_magnitude(K[a], K[b], K[c], F[f]));
          const double want = 20.0 * log10(cabs(nodal(K[a], K[b], K[c], 2.0 * M_PI * F[f] * I)));
          if (fabs(got - want) > worst) worst = fabs(got - want);
        }
  ok(worst < 1e-3, "the closed form is the network's response (0.001 dB)", worst, 1e-3);
  /* the digital coefficients are the bilinear map: H(z) at e^jw equals H(s) at 2 fo tan(w/2) */
  const double fo = 4.0 * (double)g_sr;
  worst = 0.0;
  for (int a = 0; a < 3; a++) {
    double B[4], A[4], b[4], al[4];
    omx_amp_tonestack_design(K[a], K[2 - a], K[1], fo, B, A);
    omx_amp_tonestack_analog(K[a], K[2 - a], K[1], b, al);
    for (int f = 0; f < 8; f++) {
      const double w = 2.0 * M_PI * F[f] / fo;
      const double complex z1 = cexp(-I * w), sa = 2.0 * fo * tan(w / 2.0) * I;
      const double complex hd = (B[0] + B[1] * z1 + B[2] * z1 * z1 + B[3] * z1 * z1 * z1) /
                                (A[0] + A[1] * z1 + A[2] * z1 * z1 + A[3] * z1 * z1 * z1);
      const double complex ha = (b[1] * sa + b[2] * sa * sa + b[3] * sa * sa * sa) / (1.0 + al[1] * sa + al[2] * sa * sa + al[3] * sa * sa * sa);
      const double e = fabs(20.0 * log10(cabs(hd) / cabs(ha)));
      if (e > worst) worst = e;
    }
  }
  ok(worst < 1e-3, "the digital tone stack is the bilinear map of the analog one (0.001 dB)", worst, 1e-3);
  clean();
}

/* the model's magnitude at the frequency the bilinear map puts hz at */
static double ts_warped_db(double t, double m, double l, double hz) {
  const double fo = 4.0 * (double)g_sr;
  const double wa = 2.0 * fo * tan(M_PI * hz / fo);
  return 20.0 * log10(omx_amp_tonestack_magnitude(t, m, l, wa / (2.0 * M_PI)));
}

static void arm_tone(void) {
  g_arm = "D";
  static const float S[8][3] = {{5, 5, 0}, {5, 5, 10}, {5, 0, 5}, {5, 10, 5}, {0, 5, 5}, {10, 5, 5}, {2, 8, 3}, {9, 1, 7}};
  double base[NT], db[NT];
  levels(FLAT, TONES, NT, base);
  for (int s = 0; s < 8; s++) {
    struct knobs k = FLAT;
    k.treble = S[s][0];
    k.mid = S[s][1];
    k.bass = S[s][2];
    levels(k, TONES, NT, db);
    for (int t = 0; t < NT; t++) {
      const double want = ts_warped_db(S[s][0] * 0.1, S[s][1] * 0.1, S[s][2] * 0.1, TONES[t]) - ts_warped_db(0.5, 0.5, 0.5, TONES[t]);
      ok(fabs((db[t] - base[t]) - want) < 0.05, "a tone knob moves each tone by the model's ratio (0.05 dB)", db[t] - base[t], want);
    }
  }
  clean();
}

static void arm_presence(void) {
  g_arm = "E";
  static const double F[3] = {200.0, 3500.0, 8000.0};
  static const float P[3] = {0.0f, 7.5f, 10.0f};
  double base[3], db[3];
  levels(FLAT, F, 3, base);
  for (int p = 0; p < 3; p++) {
    struct knobs k = FLAT;
    k.presence = P[p];
    levels(k, F, 3, db);
    double c[5];
    omx_eq_design(OMX_EQ_HIGHSHELF, PRES_HZ, M_SQRT1_2, ((double)P[p] - 5.0) * PRES_DB_STEP, 4.0 * (double)g_sr, c);
    for (int f = 0; f < 3; f++) {
      const double want = omx_biquad_magnitude_db_d(c, F[f], 4.0 * (double)g_sr, -200.0);
      ok(fabs((db[f] - base[f]) - want) < 0.02, "presence is the high shelf (0.02 dB)", db[f] - base[f], want);
    }
    ok(fabs(db[0] - base[0]) < 0.15, "presence leaves 200 Hz nearly alone", db[0] - base[0], 0.15);
  }
  clean();
}

static void arm_gains(void) {
  g_arm = "F";
  static const double F[1] = {640.0};
  double base, db;
  levels(FLAT, F, 1, &base);
  struct knobs k = FLAT;
  k.gain = 12.0f;
  levels(k, F, 1, &db);
  ok(fabs((db - base) - 12.0) < 0.02, "gainDb moves a quiet tone by itself", db - base, 12.0);
  k = FLAT;
  k.master = 12.0f;
  levels(k, F, 1, &db);
  ok(fabs((db - base) - 12.0) < 0.02, "masterDb moves a quiet tone by itself", db - base, 12.0);
  k = FLAT;
  k.out = -6.0f;
  levels(k, F, 1, &db);
  ok(fabs((db - base) + 6.0) < 0.02, "outputDb moves a quiet tone by itself", db - base, -6.0);
  k = FLAT;
  k.sag = 100.0f;
  levels(k, F, 1, &db);
  ok(fabs(db - base) < 0.01, "sag leaves a quiet tone alone", db - base, 0.0);
  clean();
}

/* an exact-bin tone of amplitude amp through a fresh instance at k: the second of two periods of FN frames */
#define FN 65536u
#define FBIN 2861u
/* the aliasing arm's tone: 660 Hz at 48 kHz, a guitar's high E an octave up */
#define FBIN_A 901u
static uint32_t g_bin = FBIN;
static void exact_run(struct knobs k, double amp) {
  for (uint32_t i = 0; i < 2u * FN; i++) g_l[i] = g_r[i] = (float)(amp * sin(2.0 * M_PI * (double)g_bin * (double)i / (double)FN));
  omx_amp_instance_init(&g_s, g_sr);
  resolve(&g_s, k);
  arun(&g_s, g_l, g_r, g_ol, g_or, 2u * FN);
}
/* the power at bin b of the second period (both halves of the spectrum) */
static double bin_power(uint32_t b) {
  const double w = 2.0 * M_PI * (double)b / (double)FN;
  double complex a = 0.0;
  for (uint32_t i = 0; i < FN; i++) a += (double)g_ol[FN + i] * cexp(-I * w * (double)i);
  return (b == 0 ? 1.0 : 2.0) * creal(a * conj(a)) / ((double)FN * (double)FN);
}

static void arm_harmonics(void) {
  g_arm = "G";
  struct knobs k = FLAT;
  k.gain = 24.0f;
  exact_run(k, 0.25);
  const double h1 = bin_power(FBIN), h2 = bin_power(2u * FBIN);
  ok(10.0 * log10(h2 / h1) > -45.0, "the preamp's bias puts H2 above -45 dBc", 10.0 * log10(h2 / h1), -45.0);
  static const float G[3] = {6.0f, 18.0f, 36.0f};
  double prev = -1.0;
  for (int g = 0; g < 3; g++) {
    k.gain = G[g];
    exact_run(k, 0.25);
    double tot = 0.0, fund = bin_power(FBIN);
    for (uint32_t i = 0; i < FN; i++) tot += (double)g_ol[FN + i] * (double)g_ol[FN + i];
    tot /= (double)FN;
    const double thd = (tot - fund) / fund;
    ok(thd > prev, "the distortion grows with gainDb", thd, prev);
    prev = thd;
  }
  clean();
}

static double alias_db(struct knobs k, double amp) {
  exact_run(k, amp);
  double tot = 0.0, harm = bin_power(0);
  for (uint32_t i = 0; i < FN; i++) tot += (double)g_ol[FN + i] * (double)g_ol[FN + i];
  tot /= (double)FN;
  for (uint32_t h = g_bin; h < FN / 2u; h += g_bin) harm += bin_power(h);
  return 10.0 * log10((tot - harm) / tot);
}

static void arm_alias(void) {
  g_arm = "H";
  struct knobs k = FLAT;
  k.gain = 24.0f;
  k.master = 6.0f;
  g_bin = FBIN_A;
  const double raw = alias_db(k, 0.25);
  ok(raw < -45.0, "a crunch tone with no cabinet puts less than -45 dB of its power off its harmonics", raw, -45.0);
  k.cab = 2;
  const double cab = alias_db(k, 0.25);
  ok(cab < -80.0, "through the cabinet, less than -80 dB", cab, -80.0);
  g_bin = FBIN;
  clean();
}

static void arm_sag(void) {
  g_arm = "I";
  const uint32_t n = (uint32_t)(0.4f * g_sr), w = (uint32_t)(0.05f * g_sr), e0 = (uint32_t)(0.05f * g_sr), e1 = (uint32_t)(0.3f * g_sr);
  struct knobs k = FLAT;
  k.gain = 30.0f;
  k.master = 18.0f;
  sine(g_l, n, 200.0, g_sr, 0.5);
  memcpy(g_r, g_l, n * sizeof(float));
  omx_amp_instance_init(&g_s, g_sr);
  resolve(&g_s, k);
  arun(&g_s, g_l, g_r, g_ol, g_or, n);
  const double flat_e = rms(g_ol, e0, e0 + w), flat_l = rms(g_ol, e1, e1 + w);
  ok(fabs(20.0 * log10(flat_l / flat_e)) < 0.05, "with no sag a long tone is as loud late as early", 20.0 * log10(flat_l / flat_e), 0.05);
  k.sag = 100.0f;
  omx_amp_instance_init(&g_s, g_sr);
  resolve(&g_s, k);
  arun(&g_s, g_l, g_r, g_ol, g_or, n);
  const double sag_l = rms(g_ol, e1, e1 + w);
  ok(20.0 * log10(sag_l / flat_l) < -1.0, "full sag pulls a long loud tone down", 20.0 * log10(sag_l / flat_l), -1.0);
  /* the release: 30 ms of silence after the tone */
  const uint32_t q = (uint32_t)(0.03f * g_sr), z = (uint32_t)(0.06f * g_sr);
  memset(g_xl, 0, (q + z) * sizeof(float));
  arun(&g_s, g_xl, g_xl, g_ol, g_or, z);
  const double env0 = (double)g_s.leg[0].env;
  arun(&g_s, g_xl, g_xl, g_ol, g_or, q);
  const double want = env0 * exp(-4.0 * (double)q / (0.120 * 4.0 * (double)g_sr));
  ok(fabs((double)g_s.leg[0].env / want - 1.0) < 0.05, "the sag's envelope falls with the release time (5 %)", (double)g_s.leg[0].env, want);
  clean();
}

/* the cabinet's declared sections designed here, from the values written out above */
static double cab_model_db(int c, double hz, double sr) {
  double s[5][5];
  const double *m = CAB[c];
  omx_eq_design(OMX_EQ_HIGHPASS, m[0], m[1], 0.0, sr, s[0]);
  omx_eq_design(OMX_EQ_PEAKING, m[2], m[4], m[3], sr, s[1]);
  omx_eq_design(OMX_EQ_PEAKING, m[5], m[7], m[6], sr, s[2]);
  omx_eq_design(OMX_EQ_LOWPASS, m[8], m[9], 0.0, sr, s[3]);
  memcpy(s[4], s[3], sizeof s[3]);
  double db = 0.0;
  for (int k = 0; k < 5; k++) db += omx_biquad_magnitude_db_d(s[k], hz, sr, -300.0);
  return db;
}
static double ir_db(const float *h, uint32_t n, double hz, double sr) {
  double complex a = 0.0;
  for (uint32_t i = 0; i < n; i++) a += (double)h[i] * cexp(-I * 2.0 * M_PI * hz / sr * (double)i);
  return 20.0 * log10(cabs(a));
}
/* the frequency above 1 kHz where the response first falls 3 dB under its 1 kHz level: a scan in 0.5 % steps,
 * then a bisection inside the step */
static double ir_corner(const float *h, uint32_t n, double sr) {
  double lo = 1000.0, hi = 0.0;
  for (double f = 1000.0; f < 0.45 * sr; f *= 1.005) {
    if (ir_db(h, n, f, sr) < -3.0) {
      hi = f;
      break;
    }
    lo = f;
  }
  if (hi == 0.0) return 0.45 * sr;
  for (int it = 0; it < 30; it++) {
    const double mid = 0.5 * (lo + hi);
    if (ir_db(h, n, mid, sr) > -3.0) lo = mid;
    else hi = mid;
  }
  return lo;
}

static void arm_cab(void) {
  g_arm = "J";
  static float h[OMX_AMP_INSTANCE_IR_MAX], h48[OMX_AMP_INSTANCE_IR_MAX];
  static const double F[6] = {200, 500, 1000, 2000, 4000, 8000};
  for (int c = 1; c <= 4; c++) {
    const uint32_t n = omx_amp_cab_render(c, g_sr, h);
    ok(n == (uint32_t)lrint(IR_MS * 0.001 * (double)g_sr), "the response is AMP_CAB_IR_MS long", n, IR_MS);
    ok(fabs(ir_db(h, n, REF_HZ, g_sr)) < 1e-4, "the response is 0 dB at the reference", ir_db(h, n, REF_HZ, g_sr), 0);
    const double off = cab_model_db(c - 1, REF_HZ, g_sr);
    for (int f = 0; f < 6; f++) {
      if (F[f] > 0.4 * (double)g_sr) continue;
      const double want = cab_model_db(c - 1, F[f], g_sr) - off, got = ir_db(h, n, F[f], g_sr);
      ok(fabs(got - want) < 0.5, "the response is the cabinet's declared sections (0.5 dB)", got, want);
    }
    const uint32_t n48 = omx_amp_cab_render(c, 48000.0f, h48);
    const double c48 = ir_corner(h48, n48, 48000.0), cr = ir_corner(h, n, g_sr);
    ok(fabs(cr / c48 - 1.0) < 0.02, "the -3 dB corner is the same at every rate (2 %)", cr, c48);
    /* through the instance against no cabinet */
    double off_db[NT], on_db[NT];
    struct knobs k = FLAT;
    levels(k, TONES, NT, off_db);
    k.cab = c;
    levels(k, TONES, NT, on_db);
    for (int t = 0; t < NT; t++) {
      const double want = ir_db(h, n, TONES[t], g_sr);
      ok(fabs((on_db[t] - off_db[t]) - want) < 0.05, "a tone through the cabinet moves by its response (0.05 dB)", on_db[t] - off_db[t], want);
    }
  }
  clean();
}

static void arm_mic(void) {
  g_arm = "K";
  double a[NT], b[NT];
  struct knobs k = FLAT;
  k.cab = 2;
  levels(k, TONES, NT, a);
  k.mic = 100.0f;
  levels(k, TONES, NT, b);
  const double ta = omx_tilt_a_of_slope(-MIC_DB_OCT);
  for (int t = 0; t < NT; t++) {
    const double want = 20.0 * log10(omx_tilt_magnitude(ta, REF_HZ, TONES[t], g_sr));
    ok(fabs((b[t] - a[t]) - want) < 0.02, "the mic at the edge tilts -3 dB per octave around 1 kHz (0.02 dB)", b[t] - a[t], want);
  }
  ok(b[NT - 1] - a[NT - 1] < -3.0, "the edge is darker at 4 kHz", b[NT - 1] - a[NT - 1], -3.0);
  clean();
}

static void arm_cut(void) {
  g_arm = "L";
  static const uint32_t cuts[] = {1u, 37u, 64u, 1024u};
  const uint32_t n = (uint32_t)(0.1f * g_sr);
  stimulus(g_l, g_r, n, 0x3333u, 2048u);
  omx_amp_instance_init(&g_s, g_sr);
  arun(&g_s, g_l, g_r, g_xl, g_xr, n);
  for (int c = 0; c < 4; c++) {
    omx_amp_instance_init(&g_s, g_sr);
    for (uint32_t o = 0; o < n; o += cuts[c]) omx_amp_instance_run(&g_s, g_l + o, g_r + o, g_ol + o, g_or + o, n - o < cuts[c] ? n - o : cuts[c]);
    drain();
    ok(memcmp(g_ol, g_xl, n * sizeof(float)) == 0 && memcmp(g_or, g_xr, n * sizeof(float)) == 0, "a block cut changes no sample", cuts[c], 0);
  }
  /* the engage edge: noise, bypass, engage over silence is silence */
  memset(g_xl, 0, n * sizeof(float));
  omx_amp_instance_init(&g_s, g_sr);
  arun(&g_s, g_l, g_r, g_ol, g_or, n);
  omx_amp_instance_resolve(&g_s, 1, 18, 5, 5, 5, 5, 30, 6, 2, 25, 0);
  omx_amp_instance_resolve(&g_s, 0, 18, 5, 5, 5, 5, 30, 6, 2, 25, 0);
  arun(&g_s, g_xl, g_xl, g_ol, g_or, n);
  uint32_t back = 0u;
  for (uint32_t i = 0; i < n; i++) back += g_ol[i] != 0.0f || g_or[i] != 0.0f;
  ok(back == 0u, "after a bypass the old state does not come back", back, 0);
  clean();
  static const float W[] = {NAN, INFINITY, -INFINITY, 1e30f, -1e30f, -1.0f};
  static const int C[] = {-1, 99, 0, 4, 2, 1};
  stimulus(g_l, g_r, 512u, 0x77u, 128u);
  g_counting = 1;
  for (int a = 0; a < 6; a++)
    for (int b = 0; b < 6; b++) {
      omx_amp_instance_init(&g_s, g_sr);
      omx_amp_instance_resolve(&g_s, 0, W[a], W[b], W[a], W[b], W[a], W[b], W[a], C[b], W[a], W[b]);
      omx_amp_instance_run(&g_s, g_l, g_r, g_ol, g_or, 512u);
      drain();
      ok(g_s.cab >= 0 && g_s.cab < 5 && g_s.stage_gain <= 15.85f && g_s.master <= 15.85f && g_s.out <= 3.99f && g_s.sag_k <= 1.0f,
         "hostile words land inside the travels", g_s.stage_gain, 15.85);
    }
  g_counting = 0;
  ok(g_allocs == 0, "nothing allocates", (double)g_allocs, 0);
  clean();
}

OMX_INSTANCE_ORACLE_MAIN("amp_instance", arm_identity(); arm_unity(); arm_model(); arm_tone(); arm_presence(); arm_gains();
                         arm_harmonics(); arm_alias(); arm_sag(); arm_cab(); arm_mic(); arm_cut();)
