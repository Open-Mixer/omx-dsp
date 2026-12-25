// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
//
// The bleed suppressor (fx/debleed_instance.h) at each of the nine oracle rates, both blocks:
//   A  a rate outside the set is refused; a steady bypass is the input, bit for bit, at latency 0, engaged the latency
//      is 2B (the house rule); a bypass toggled mid-tone crossfades with no step past the tone's own plus the
//      crossfade's slope, and each fade lands on the input bit for bit;
//   B  the latency is exactly 2B: an impulse comes out 2B frames later at its height, and with no reference the output
//      is the input delayed by 2B (within -100 dB), at a mix of 100 and of 0;
//   C  silent references are unity: none handed, null pointers and all-zero blocks each give the delayed input, a cut of
//      0 dB, no learning and no predicted bleed;
//   D  a known bleed is learned and cut: two reference noises leak into the target through a delay and a low-pass at
//      -20 dB; after 3 s of bleed alone the bleed-only output is at least 5 dB down, and an own source 26 dB over the
//      bleed, played while the references play, survives within 0.1 dB (the projection of the with/without
//      difference on it, the evaluation's injected-own measure); no band's gain ever exceeds 1; at a mix of 0 the
//      same scene is the input, delayed;
//   E  hold freezes the model, a reset edge forgets it (unity again), learnSpeed 0 learns nothing;
//   F  the waveform canceller comes up off and changes nothing; on, it takes a static coherent path at least 20 dB down
//      with the suppressor's cut at 0 dB; its latency is the same 2B;
//   G  one run cut into blocks of 1, 77 and 1024 is the same output, bit for bit;
//   H  hostile words land inside the travels, the ledger is clean, nothing allocates.
#define OMX_CONTRACT_STORAGE 1
#include <omx-dsp/fx/debleed_instance.h>

#include "instance_oracle.h"
#include "instance_no_alloc.h"

#define MAXN 1700000u
static float g_t[MAXN], g_own[MAXN], g_r1[MAXN], g_r2[MAXN], g_o1[MAXN], g_o2[MAXN], g_x[MAXN];
static OmxDebleedInstance g_d;

/* the defaults, the block as given, the depth, mix, learn, reset and cancel as given */
static void set(OmxDebleedInstance *s, int bypass, int block, float depth, int learn, int reset, float mix, int cancel) {
  omx_debleed_instance_resolve(s, bypass, depth, 1.5f, 9.0f, 0.8f, 0.2f, 10.0f, block, learn, reset, mix, cancel);
}

static void drun(const float *in, const float *const *refs, uint32_t k, float *out, uint32_t n) {
  const float *r[OMX_DEBLEED_INSTANCE_REFS];
  for (uint32_t o = 0; o < n; o += 1000u) {
    const uint32_t m = n - o < 1000u ? n - o : 1000u;
    for (uint32_t j = 0; j < k; j++) r[j] = refs && refs[j] ? refs[j] + o : NULL;
    omx_debleed_instance_run(&g_d, in + o, refs ? r : NULL, k, out + o, m);
    drain();
  }
}

static uint32_t lcg_state;
static float noise(void) {
  lcg_state = lcg_state * 1664525u + 1013904223u;
  return (float)(int32_t)(lcg_state >> 8) / 8388608.0f - 1.0f; /* uniform in [-1, 1) */
}

static double energy(const float *x, uint32_t from, uint32_t to) {
  double e = 0.0;
  for (uint32_t i = from; i < to; i++) e += (double)x[i] * x[i];
  return e;
}

/* the worst |out[i + L] - in[i]| over [from, to), dB of the input's RMS there */
static double delayed_error_db(const float *in, const float *out, uint32_t lat, uint32_t from, uint32_t to) {
  double e = 0.0;
  for (uint32_t i = from; i < to; i++) {
    const double d = (double)out[i + lat] - (double)in[i];
    e += d * d;
  }
  return 10.0 * log10((e + 1e-300) / (energy(in, from, to) + 1e-300));
}

static void arm_identity(void) {
  g_arm = "A";
  ok(omx_debleed_instance_init(&g_d, 11025.0f) == 0, "a rate outside the oracle set is refused", 1, 0);
  const uint32_t n = 8192u;
  lcg_state = 0x1234u;
  for (uint32_t i = 0; i < n; i++) g_t[i] = 0.5f * noise();
  for (int bk = 0; bk < 2; bk++) {
    omx_debleed_instance_init(&g_d, g_sr);
    set(&g_d, 1, bk, -12.0f, 0, 0, 100.0f, 0);
    const float *refs[2] = {g_t, g_t};
    const uint32_t B = OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[bk], L = 2u * B;
    drun(g_t, refs, 2u, g_o1, n);
    /* bypassed from the first block: one B-frame fade in from the engaged body (silence, its frames still filling),
     * then steady */
    ok(memcmp(g_o1 + B, g_t + B, (n - B) * sizeof(float)) == 0, "a steady bypass is the input, bit for bit", 1, 0);
    ok(omx_debleed_instance_latency(&g_d) == 0u, "bypassed, the latency is 0", omx_debleed_instance_latency(&g_d), 0);
    set(&g_d, 0, bk, -12.0f, 0, 0, 100.0f, 0);
    ok(omx_debleed_instance_latency(&g_d) == L, "engaged, the latency is 2B", omx_debleed_instance_latency(&g_d), L);
    /* THE TOGGLE: a 1 kHz tone at A = 0.5, no reference (the engaged body is the tone delayed by 2B), the bypass toggled
     * every 3000 frames. The bound: a body's own step is at most S = 2A sin(w/2); a crossfade y = f + (t - f)k/B adds
     * (1 - g) df + g dt, no more than S, and (t - f)/B, no more than 2A/B; a float's rounding on top. A hard switch
     * steps by |x(n) - x(n - 2B)|, up to 2A. */
    const double A = 0.5, w = 2.0 * M_PI * 1000.0 / (double)g_sr, S = 2.0 * A * sin(w / 2.0);
    const uint32_t m = (uint32_t)(0.5f * g_sr);
    sine(g_t, m, 1000.0, (double)g_sr, A);
    omx_debleed_instance_init(&g_d, g_sr);
    double worst = 0.0, quiet = 0.0;
    for (uint32_t o = 0; o < m; o += 3000u) {
      set(&g_d, (int)((o / 3000u) & 1u), bk, -12.0f, 0, 0, 100.0f, 0);
      drun(g_t + o, NULL, 0u, g_o1 + o, m - o < 3000u ? m - o : 3000u);
    }
    omx_debleed_instance_init(&g_d, g_sr);
    set(&g_d, 0, bk, -12.0f, 0, 0, 100.0f, 0);
    drun(g_t, NULL, 0u, g_o2, m);
    for (uint32_t i = L + 1u; i < m; i++) {
      worst = fmax(worst, fabs((double)g_o1[i] - (double)g_o1[i - 1u]));
      quiet = fmax(quiet, fabs((double)g_o2[i] - (double)g_o2[i - 1u]));
    }
    if (getenv("DEBLEED_SHOW")) printf("A @ %.0f B %u: toggled step %.5f, untoggled %.5f, bound %.5f\n", (double)g_sr, B, worst, quiet, S + 2.0 * A / B + 1e-5);
    ok(worst <= S + 2.0 * A / (double)B + 1e-5, "a bypass toggled through the crossfade has no step past the bound", worst, S + 2.0 * A / B);
    /* each fade lands: B frames after a bypass edge the output is the input, bit for bit */
    ok(memcmp(g_o1 + 3000u + B, g_t + 3000u + B, (3000u - B) * sizeof(float)) == 0, "the fade lands on the input, bit for bit", 1, 0);
  }
  clean();
}

static void arm_latency(void) {
  g_arm = "B";
  const uint32_t n = 16384u;
  for (int bk = 0; bk < 2; bk++) {
    const uint32_t L = 2u * OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[bk];
    /* an impulse, away from the start */
    memset(g_t, 0, n * sizeof(float));
    g_t[3001] = 1.0f;
    omx_debleed_instance_init(&g_d, g_sr);
    set(&g_d, 0, bk, -12.0f, 0, 0, 100.0f, 0);
    drun(g_t, NULL, 0u, g_o1, n);
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; i++)
      if (fabsf(g_o1[i]) > fabsf(g_o1[at])) at = i;
    ok(at == 3001u + L, "an impulse comes out exactly 2B later", at, 3001u + L);
    ok(fabsf(g_o1[at] - 1.0f) < 1e-5f, "at its height", g_o1[at], 1.0);
    double rest = 0.0;
    for (uint32_t i = 0; i < n; i++)
      if (i != at) rest += (double)g_o1[i] * g_o1[i];
    ok(rest < 1e-10, "and nothing else comes out", rest, 1e-10);
    /* noise, at a mix of 100 and 0 */
    lcg_state = 0x51u;
    for (uint32_t i = 0; i < n; i++) g_t[i] = 0.7f * noise();
    for (int mx = 0; mx < 2; mx++) {
      omx_debleed_instance_init(&g_d, g_sr);
      set(&g_d, 0, bk, -12.0f, 0, 0, mx ? 0.0f : 100.0f, 0);
      drun(g_t, NULL, 0u, g_o1, n);
      const double e = delayed_error_db(g_t, g_o1, L, L, n - L);
      ok(e < -100.0, "with no reference the output is the input delayed by 2B", e, -100.0);
    }
  }
  clean();
}

static void arm_silent(void) {
  g_arm = "C";
  const uint32_t n = (uint32_t)(1.5f * g_sr);
  lcg_state = 0x99u;
  for (uint32_t i = 0; i < n; i++) g_t[i] = 0.5f * noise();
  memset(g_r1, 0, n * sizeof(float));
  const uint32_t L = 2u * OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[OMX_DEBLEED_BLOCKS_DEFAULT];
  for (int way = 0; way < 3; way++) {
    const float *zeros[8] = {g_r1, g_r1, g_r1, g_r1, g_r1, g_r1, g_r1, g_r1};
    const float *nulls[8] = {0};
    omx_debleed_instance_init(&g_d, g_sr);
    if (way == 0) drun(g_t, NULL, 0u, g_o1, n);
    if (way == 1) drun(g_t, nulls, 8u, g_o1, n);
    if (way == 2) drun(g_t, zeros, 8u, g_o1, n);
    const double e = delayed_error_db(g_t, g_o1, L, L, n - L);
    ok(e < -100.0, "silent references pass the target at unity (delayed)", e, -100.0);
    ok(omx_debleed_instance_reduction_db(&g_d) == 0.0f, "and cut 0 dB", omx_debleed_instance_reduction_db(&g_d), 0);
    ok(omx_debleed_instance_learning_bands(&g_d) == 0.0f, "and learn nothing", omx_debleed_instance_learning_bands(&g_d), 0);
    ok(omx_debleed_instance_bleed_db(&g_d) == -120.0f, "and predict no bleed", omx_debleed_instance_bleed_db(&g_d), -120);
  }
  clean();
}

/* the scene: two references, continuous; bleed into the target through a delay and a low-pass at -20 dB; the own
 * source a third noise 26 dB over the bleed between `on` and `off` seconds (none when `own` is 0) */
static uint32_t scene(uint32_t n, int own, double on, double off) {
  lcg_state = 0xabcdu;
  for (uint32_t i = 0; i < n; i++) {
    g_r1[i] = 0.25f * noise();
    g_r2[i] = 0.25f * noise();
  }
  lcg_state = 0x7777u;
  for (uint32_t i = 0; i < n; i++) g_own[i] = 0.5f * noise();
  const uint32_t d1 = (uint32_t)(0.0004 * g_sr), d2 = (uint32_t)(0.0011 * g_sr);
  const double p = exp(-2.0 * M_PI * 2000.0 / (double)g_sr);
  double lp = 0.0;
  const uint32_t i0 = (uint32_t)(on * g_sr), i1 = (uint32_t)(off * g_sr);
  for (uint32_t i = 0; i < n; i++) {
    const double a = i >= d1 ? g_r1[i - d1] : 0.0;
    lp = (1.0 - p) * (i >= d2 ? g_r2[i - d2] : 0.0) + p * lp;
    double t = 0.1 * a + 0.2 * lp;
    if (!(own && i >= i0 && i < i1)) g_own[i] = 0.0f;
    t += g_own[i];
    g_t[i] = (float)t;
  }
  return i0;
}

static void arm_learn(void) {
  g_arm = "D";
  for (int bk = 0; bk < 2; bk++) {
    const uint32_t L = 2u * OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[bk];
    const uint32_t n = (uint32_t)(7.0f * g_sr);
    const float *refs[2] = {g_r1, g_r2};
    /* without the own source */
    scene(n, 0, 3.0, 5.0);
    memcpy(g_x, g_t, n * sizeof(float));
    omx_debleed_instance_init(&g_d, g_sr);
    set(&g_d, 0, bk, -12.0f, 0, 0, 100.0f, 0);
    double gmax = 0.0;
    for (uint32_t o = 0; o < n; o += 4096u) {
      const float *r[2] = {g_r1 + o, g_r2 + o};
      drun(g_x + o, r, 2u, g_o2 + o, n - o < 4096u ? n - o : 4096u);
      for (uint32_t b = 0; b < g_d.bands; b++) gmax = fmax(gmax, g_d.g[b]);
    }
    ok(gmax <= 1.0, "no band's gain ever exceeds 1", gmax, 1.0);
    const uint32_t m0 = (uint32_t)(5.5 * g_sr), m1 = (uint32_t)(7.0 * g_sr) - L;
    const double cut = 10.0 * log10(energy(g_o2, m0 + L, m1 + L) / energy(g_x, m0, m1));
    if (getenv("DEBLEED_SHOW")) printf("D @ %.0f B %u: bleed %.2f dB\n", (double)g_sr, OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[bk], cut);
    ok(cut <= -5.0, "a learned bleed is cut at least 5 dB", cut, -5.0);
    ok(cut >= -12.5, "and no deeper than the floor", cut, -12.5);
    /* the same bleed at a mix of 0: the input, delayed */
    omx_debleed_instance_init(&g_d, g_sr);
    set(&g_d, 0, bk, -12.0f, 0, 0, 0.0f, 0);
    drun(g_x, refs, 2u, g_o1, n);
    const double dry = delayed_error_db(g_x, g_o1, L, L, n - L);
    ok(dry < -100.0, "at a mix of 0 a learned bleed is the input, delayed", dry, -100.0);
    /* with the own source between 3 and 5 s */
    scene(n, 1, 3.0, 5.0);
    omx_debleed_instance_init(&g_d, g_sr);
    set(&g_d, 0, bk, -12.0f, 0, 0, 100.0f, 0);
    drun(g_t, refs, 2u, g_o1, n);
    const uint32_t a0 = (uint32_t)(3.2 * g_sr), a1 = (uint32_t)(4.9 * g_sr);
    double num = 0.0, den = 0.0;
    for (uint32_t i = a0; i < a1; i++) {
      const double diff = (double)g_o1[i + L] - (double)g_o2[i + L];
      num += diff * g_own[i];
      den += (double)g_own[i] * g_own[i];
    }
    const double own_db = 20.0 * log10(num / den);
    if (getenv("DEBLEED_SHOW")) printf("D @ %.0f B %u: own %.3f dB\n", (double)g_sr, OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[bk], own_db);
    ok(fabs(own_db) <= 0.1, "an own source 26 dB over the bleed survives within 0.1 dB", own_db, 0.1);
  }
  clean();
}

static void arm_hold_reset(void) {
  g_arm = "E";
  const uint32_t n = (uint32_t)(3.0f * g_sr);
  const float *refs[2] = {g_r1, g_r2};
  scene(n, 0, 0.0, 0.0);
  omx_debleed_instance_init(&g_d, g_sr);
  set(&g_d, 0, 1, -12.0f, 0, 0, 100.0f, 0);
  drun(g_t, refs, 2u, g_o1, n);
  double before[OMX_DEBLEED_INSTANCE_FEATURES][OMX_DEBLEED_INSTANCE_BANDS_MAX];
  memcpy(before, g_d.gw, sizeof before);
  double sum = 0.0;
  for (uint32_t j = 0; j < OMX_DEBLEED_INSTANCE_FEATURES; j++)
    for (uint32_t b = 0; b < g_d.bands; b++) sum += before[j][b];
  ok(sum > 0.0, "the model has learned", sum, 0);
  set(&g_d, 0, 1, -12.0f, 1, 0, 100.0f, 0);
  drun(g_t, refs, 2u, g_o1, n / 2u);
  ok(memcmp(before, g_d.gw, sizeof before) == 0, "hold freezes the model", 1, 0);
  ok(omx_debleed_instance_learning_bands(&g_d) > 0.0f, "while the detector still says learn", omx_debleed_instance_learning_bands(&g_d), 0);
  set(&g_d, 0, 1, -12.0f, 0, 1, 100.0f, 0);
  double after = 0.0, gmin = 1.0;
  for (uint32_t j = 0; j < OMX_DEBLEED_INSTANCE_FEATURES; j++)
    for (uint32_t b = 0; b < g_d.bands; b++) after += g_d.gw[j][b];
  for (uint32_t b = 0; b < g_d.bands; b++) gmin = fmin(gmin, g_d.g[b]);
  ok(after == 0.0 && gmin == 1.0, "a reset edge forgets the model and comes back at unity", after, 0);
  /* reset held on learns nothing; turned off, the model learns again */
  drun(g_t, refs, 2u, g_o1, n / 3u);
  after = 0.0;
  for (uint32_t j = 0; j < OMX_DEBLEED_INSTANCE_FEATURES; j++)
    for (uint32_t b = 0; b < g_d.bands; b++) after += g_d.gw[j][b];
  ok(after == 0.0, "while reset is on nothing is learned", after, 0);
  set(&g_d, 0, 1, -12.0f, 0, 0, 100.0f, 0);
  drun(g_t, refs, 2u, g_o1, n / 3u);
  after = 0.0;
  for (uint32_t j = 0; j < OMX_DEBLEED_INSTANCE_FEATURES; j++)
    for (uint32_t b = 0; b < g_d.bands; b++) after += g_d.gw[j][b];
  ok(after > 0.0, "and turned off, the model learns again", after, 0);
  omx_debleed_instance_init(&g_d, g_sr);
  omx_debleed_instance_resolve(&g_d, 0, -12.0f, 1.5f, 9.0f, 0.8f, 0.0f, 10.0f, 1, 0, 0, 100.0f, 0);
  drun(g_t, refs, 2u, g_o1, n);
  after = 0.0;
  for (uint32_t j = 0; j < OMX_DEBLEED_INSTANCE_FEATURES; j++)
    for (uint32_t b = 0; b < g_d.bands; b++) after += g_d.gw[j][b];
  ok(after == 0.0, "learnSpeed 0 learns nothing", after, 0);
  clean();
}

static void arm_cancel(void) {
  g_arm = "F";
  const uint32_t n = (uint32_t)(4.0f * g_sr), L = 512u;
  /* the reference band-limited under DEBLEED_MDF_FMAX_HZ (four one-poles at 1 kHz), where the canceller adapts */
  lcg_state = 0x4242u;
  const double p = exp(-2.0 * M_PI * 1000.0 / (double)g_sr);
  double z[4] = {0};
  for (uint32_t i = 0; i < n; i++) {
    double v = noise();
    for (int j = 0; j < 4; j++) v = z[j] = (1.0 - p) * v + p * z[j];
    g_r1[i] = (float)(1.5 * v);
  }
  const uint32_t d1 = 37u, d2 = 80u;
  for (uint32_t i = 0; i < n; i++)
    g_t[i] = (float)(0.2 * (i >= d1 ? g_r1[i - d1] : 0.0) - 0.1 * (i >= d2 ? g_r1[i - d2] : 0.0));
  const float *refs[1] = {g_r1};
  /* the cut at 0 dB: the suppressor is unity, so what moves is the canceller */
  omx_debleed_instance_init(&g_d, g_sr);
  set(&g_d, 0, 1, 0.0f, 0, 0, 100.0f, 0);
  ok(g_d.cancel == 0, "the canceller comes up off", g_d.cancel, 0);
  drun(g_t, refs, 1u, g_o1, n);
  const double e0 = delayed_error_db(g_t, g_o1, L, L, n - L);
  ok(e0 < -100.0, "off, it changes nothing", e0, -100.0);
  omx_debleed_instance_init(&g_d, g_sr);
  set(&g_d, 0, 1, 0.0f, 0, 0, 100.0f, 1);
  ok(omx_debleed_instance_latency(&g_d) == L, "on, the latency is the same 2B", omx_debleed_instance_latency(&g_d), L);
  drun(g_t, refs, 1u, g_o1, n);
  const uint32_t m0 = (uint32_t)(3.0 * g_sr), m1 = n - L;
  const double cut = 10.0 * log10(energy(g_o1, m0 + L, m1 + L) / energy(g_t, m0, m1));
  if (getenv("DEBLEED_SHOW")) printf("F @ %.0f: canceller %.2f dB\n", (double)g_sr, cut);
  ok(cut <= -20.0, "on, a static coherent path is taken at least 20 dB down", cut, -20.0);
  clean();
}

static void arm_cut(void) {
  g_arm = "G";
  static const uint32_t cuts[] = {1u, 77u, 1024u};
  const uint32_t n = (uint32_t)(0.6f * g_sr);
  scene(n, 1, 0.3, 0.4);
  const float *refs[2] = {g_r1, g_r2};
  for (int cn = 0; cn < 2; cn++) {
    omx_debleed_instance_init(&g_d, g_sr);
    set(&g_d, 0, 1, -12.0f, 0, 0, 100.0f, cn);
    omx_debleed_instance_run(&g_d, g_t, refs, 2u, g_x, n);
    drain();
    for (int c = 0; c < 3; c++) {
      omx_debleed_instance_init(&g_d, g_sr);
      set(&g_d, 0, 1, -12.0f, 0, 0, 100.0f, cn);
      for (uint32_t o = 0; o < n; o += cuts[c]) {
        const float *r[2] = {g_r1 + o, g_r2 + o};
        omx_debleed_instance_run(&g_d, g_t + o, r, 2u, g_o1 + o, n - o < cuts[c] ? n - o : cuts[c]);
        if ((o & 2047u) == 0u) drain();
      }
      ok(memcmp(g_o1, g_x, n * sizeof(float)) == 0, "a block cut changes no sample", cuts[c], cn);
    }
  }
  clean();
}

static void arm_hostile(void) {
  g_arm = "H";
  static const float W[] = {NAN, INFINITY, -INFINITY, 1e30f, -1e30f, -1.0f};
  static const int C[] = {-1, 2, 99, 0, 1, -7};
  const uint32_t n = 2048u;
  scene(n, 1, 0.0, 1.0);
  /* nine handed: the ninth is not read */
  const float *refs[9] = {g_r1, g_r2, g_r1, g_r2, g_r1, g_r2, g_r1, g_r2, g_r1};
  g_counting = 1;
  for (int a = 0; a < 6; a++)
    for (int b = 0; b < 6; b++) {
      omx_debleed_instance_init(&g_d, g_sr);
      omx_debleed_instance_resolve(&g_d, 0, W[a], W[b], W[a], W[b], W[a], W[b], C[a], C[b], C[a], W[b], C[b]);
      omx_debleed_instance_run(&g_d, g_t, refs, 9u, g_o1, n);
      drain();
      ok(g_d.floor > 0.0 && g_d.floor <= 1.0 && g_d.depth >= 0.0 && g_d.depth <= 1.0 && g_d.over >= 1.0 && g_d.over <= 3.0 &&
             g_d.mu >= 0.0 && g_d.mu <= 1.0 && g_d.room_tail_s >= 0.2f && g_d.room_tail_s <= 2.0f && g_d.block_id < 2u,
         "hostile words land inside the travels", g_d.floor, 1);
      int fin = 1;
      for (uint32_t i = 0; i < n; i++) fin &= isfinite(g_o1[i]);
      ok(fin, "and the output stays finite", fin, 1);
    }
  g_counting = 0;
  ok(g_allocs == 0, "nothing allocates", (double)g_allocs, 0);
  clean();
}

OMX_INSTANCE_ORACLE_MAIN("debleed_instance", arm_identity(); arm_latency(); arm_silent(); arm_learn(); arm_hold_reset();
                         arm_cancel(); arm_cut(); arm_hostile();)
