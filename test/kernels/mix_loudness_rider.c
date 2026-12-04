// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>

#include <float.h>

#include <omxdsp/mix/omx_loudness_rider.h>

/* ---- a bus's loudness rider (mix/omx_loudness_rider.h, omx_loudness.h's gated window and walk). At each
 * of the nine oracle rates, a stereo 997 Hz tone whose level is set in closed form from the K-weighting's
 * own magnitude at 997 Hz, through the rider in 64-frame blocks, its output measured by a second, separate
 * omx_loudness; target -23 LUFS, speed 1 dB/s, deadband 1 LU, gate 20 LU under the target, range +6/-12 dB
 * unless a case says otherwise:
 *   -33 LUFS in, boost 12 (the default +6 cannot reach a 10 dB lift; the case asks for the lift): the
 *   output's short-term within -23 +- 0.5 LU at 13 s, and no tick moves the gain more than
 *   (1 + 0.05) dB/s; the gain lands on +10 within 0.05 dB;
 *   -40 LUFS in: the gain stops at +6.00 +- 0.01 dB (the range; -50 LUFS, the case as first written, sits
 *   under the gate at -43 and freezes the gain at 0, which a further check holds);
 *   -23.5 LUFS in: the gain stays 0.00 +- 0.01 dB and the output is the input, bit for bit (the deadband);
 *   the -33 tone, 10 s of digital silence, 10 s of pink noise near -63 LUFS (room tone), the tone again:
 *   the gain holds within 0.01 dB through the silence and the room tone, the rider reads frozen, and
 *   the output's short-term never passes -23 + 0.5 LU after the tone returns;
 *   a tone alternating +-3 LU every second around -33 LUFS: the gain's peak-to-peak over the last 20 s
 *   of 40 is under 0.5 dB (no pumping);
 *   one run cut into blocks of 1, 64, 441 and 1024 is the same output, bit for bit. ---------------- */

#define LR_Q 64u
#define LR_TARGET (-23.0f)
#define LR_SPEED 1.0f
#define LR_HOLD 1.0f
#define LR_GATE 20.0f
#define LR_F 997.0
static const float LR_RATES[OMX_ORACLE_FULL_RATES_COUNT] = OMX_ORACLE_FULL_RATES_INIT;
static struct omx_loudness_rider g_lr, g_lr2;
static struct omx_loudness g_lr_out;

/* |K(f)|^2 of BS.1770's K-weighting at `sr`, from the designed sections */
static double lr_k2(double f, double sr) {
  double c[2][5];
  omx_loudness_kweight_design(sr, c);
  const double w = 2.0 * M_PI * f / sr;
  double m = 1.0;
  for (int s = 0; s < 2; s++) {
    const double complex z1 = cexp(-I * w), z2 = cexp(-2.0 * I * w);
    const double complex h = (c[s][0] + c[s][1] * z1 + c[s][2] * z2) / (1.0 + c[s][3] * z1 + c[s][4] * z2);
    m *= creal(h * conj(h));
  }
  return m;
}

/* the per-leg amplitude of a stereo sine at `f` that reads `lufs` */
static double lr_amp(double lufs, double sr) {
  /* two legs of mean square A^2/2 each, K-weighted: ms = A^2 |K|^2 */
  return sqrt(pow(10.0, (lufs - OMX_LOUDNESS_OFFSET_LU) / 10.0) / lr_k2(LR_F, sr));
}

struct lr_src {
  double c, s, rc, rs;
  uint32_t pink_seed;
  double b0, b1, b2;
};

static void lr_src_init(struct lr_src *g, double sr) {
  g->c = 1.0;
  g->s = 0.0;
  g->rc = cos(2.0 * M_PI * LR_F / sr);
  g->rs = sin(2.0 * M_PI * LR_F / sr);
  g->pink_seed = 0x9e3779b9u;
  g->b0 = g->b1 = g->b2 = 0.0;
}

/* `n` frames: a tone of amplitude `a`, or pink noise of scale `pk` (Kellet's economy filter), or silence */
static void lr_fill(struct lr_src *g, float *l, float *r, uint32_t n, double a, double pk) {
  for (uint32_t i = 0; i < n; i++) {
    double x = 0.0;
    if (a > 0.0) x = a * g->s;
    if (pk > 0.0) {
      g->pink_seed ^= g->pink_seed << 13;
      g->pink_seed ^= g->pink_seed >> 17;
      g->pink_seed ^= g->pink_seed << 5;
      const double w = (double)(int32_t)g->pink_seed / 2147483648.0;
      g->b0 = 0.99765 * g->b0 + w * 0.0990460;
      g->b1 = 0.96300 * g->b1 + w * 0.2965164;
      g->b2 = 0.57000 * g->b2 + w * 1.0526913;
      x = pk * (g->b0 + g->b1 + g->b2 + w * 0.1848);
    }
    const double c = g->c * g->rc - g->s * g->rs;
    g->s = g->s * g->rc + g->c * g->rs;
    g->c = c;
    l[i] = (float)x;
    r[i] = (float)x;
  }
}

/* one 10 ms tick's worth of frames of a run, measured at the output */
static void lr_block(struct omx_loudness_rider *rd, float *l, float *r, uint32_t n) {
  omx_loudness_rider_run(rd, l, r, n);
  const float *const legs[2] = {l, r};
  omx_loudness_process_energy(&g_lr_out, legs, n);
}

static float g_lr_l[LR_Q], g_lr_r[LR_Q], g_lr_il[LR_Q], g_lr_ir[LR_Q];

static void lr_arm(struct omx_loudness_rider *rd, float sr, float boost) {
  omx_loudness_rider_init(rd, sr, 2u, LR_TARGET, boost, 12.0f, LR_SPEED, LR_HOLD, LR_GATE);
  omx_loudness_init(&g_lr_out, sr, 2u, NULL);
}

/* run `seconds` of tone `a` (or noise `pk`); track the gain's worst tick step, its extremes, the output's
 * highest short-term; return the frames run */
struct lr_track {
  float max_step, gmin, gmax;
  double st_max;
  int unfrozen;
};
static void lr_run(struct omx_loudness_rider *rd, struct lr_src *g, double seconds, double a, double pk, struct lr_track *t) {
  const uint32_t frames = (uint32_t)(seconds * (double)rd->meter.sub_len * 100.0 + 0.5);
  float last = omx_loudness_rider_gain_db(rd);
  for (uint32_t o = 0; o < frames; o += LR_Q) {
    const uint32_t m = frames - o < LR_Q ? frames - o : LR_Q;
    lr_fill(g, g_lr_l, g_lr_r, m, a, pk);
    lr_block(rd, g_lr_l, g_lr_r, m);
    const float gd = omx_loudness_rider_gain_db(rd);
    if (t) {
      const float st = fabsf(gd - last);
      if (st > t->max_step) t->max_step = st;
      if (gd < t->gmin) t->gmin = gd;
      if (gd > t->gmax) t->gmax = gd;
      const double s = omx_loudness_short_term(&g_lr_out);
      if (s > t->st_max) t->st_max = s;
      if (!omx_loudness_rider_frozen(rd)) t->unfrozen++;
    }
    last = gd;
  }
}

static void lr_track_reset(struct lr_track *t, struct omx_loudness_rider *rd) {
  t->max_step = 0.0f;
  t->gmin = t->gmax = omx_loudness_rider_gain_db(rd);
  t->st_max = -INFINITY;
  t->unfrozen = 0;
}

static void arm_mix_loudness_rider(void) {
  g_arm = "mix_loudness_rider";
  for (uint32_t ri = 0; ri < OMX_ORACLE_FULL_RATES_COUNT; ri++) {
    const float sr = LR_RATES[ri];
    struct lr_src g;
    struct lr_track t;

    /* the source is the level it says: the meter alone reads -33.00 */
    lr_src_init(&g, sr);
    omx_loudness_init(&g_lr_out, sr, 2u, NULL);
    {
      const double a = lr_amp(-33.0, sr);
      for (uint32_t o = 0; o < (uint32_t)sr * 4u; o += LR_Q) {
        lr_fill(&g, g_lr_l, g_lr_r, LR_Q, a, 0.0);
        const float *const legs[2] = {g_lr_l, g_lr_r};
        omx_loudness_process_energy(&g_lr_out, legs, LR_Q);
      }
      ok(fabs(omx_loudness_short_term(&g_lr_out) + 33.0) <= 0.02, "the stimulus reads its closed-form loudness",
         omx_loudness_short_term(&g_lr_out), -33.0);
    }

    /* -33 in, boost 12: up 10 dB at no more than the speed, delivered at the target */
    lr_src_init(&g, sr);
    lr_arm(&g_lr, sr, 12.0f);
    lr_track_reset(&t, &g_lr);
    lr_run(&g_lr, &g, 13.0, lr_amp(-33.0, sr), 0.0, &t);
    const double st13 = omx_loudness_short_term(&g_lr_out);
    ok(fabs(st13 + 23.0) <= 0.5, "-33 LUFS in: the output's short-term is -23 +- 0.5 at 13 s", st13, -23.0);
    const float per_block = (LR_SPEED + 0.05f) / 100.0f; /* a 64-frame block crosses at most one 10 ms tick */
    const float worst_step = t.max_step;
    ok(t.max_step <= per_block, "the gain never moves faster than 1 dB/s (+0.05)", t.max_step, per_block);
    lr_run(&g_lr, &g, 5.0, lr_amp(-33.0, sr), 0.0, NULL);
    const float g33 = omx_loudness_rider_gain_db(&g_lr);
    ok(fabsf(g33 - 10.0f) <= 0.05f && !g_lr.moving, "-33 LUFS in: the gain lands on +10 and rests", g33, 10.0);
    ok(fabsf(omx_loudness_rider_input_lufs(&g_lr) + 33.0f) <= 0.05f, "the input reading is the gated window, -33",
       omx_loudness_rider_input_lufs(&g_lr), -33.0);

    /* the same run continues: silence, room tone, the tone again */
    lr_track_reset(&t, &g_lr);
    lr_run(&g_lr, &g, 10.0, 0.0, 0.0, &t);
    const float g_sil_lo = t.gmin, g_sil_hi = t.gmax;
    const int unfrozen_sil = t.unfrozen;
    /* the room tone near -63 LUFS: the noise's own scale, measured once on a fresh meter */
    double pk = 1.0;
    {
      struct lr_src pg = g;
      static struct omx_loudness m;
      omx_loudness_init(&m, sr, 2u, NULL);
      for (uint32_t o = 0; o < (uint32_t)sr * 4u; o += LR_Q) {
        lr_fill(&pg, g_lr_il, g_lr_ir, LR_Q, 0.0, 1.0);
        const float *const legs[2] = {g_lr_il, g_lr_ir};
        omx_loudness_process_energy(&m, legs, LR_Q);
      }
      pk = pow(10.0, (-63.0 - omx_loudness_short_term(&m)) / 20.0);
    }
    lr_track_reset(&t, &g_lr);
    lr_run(&g_lr, &g, 10.0, 0.0, pk, &t);
    const double room = omx_loudness_short_term(&g_lr_out) - (double)omx_loudness_rider_gain_db(&g_lr);
    ok(room < -60.0 && room > -66.0, "the room tone reads near -63 LUFS before the gain", room, -63.0);
    const float lo = fminf(g_sil_lo, t.gmin), hi = fmaxf(g_sil_hi, t.gmax);
    ok(hi - lo <= 0.01f && fabsf(lo - g33) <= 0.01f, "the gain holds within 0.01 dB through silence and room tone", hi - lo, 0.01);
    /* frozen once the momentary block has emptied below the gate: at most the first 400 ms of each */
    const int open_ticks = unfrozen_sil + t.unfrozen;
    const int limit = (int)(0.4 * sr / LR_Q) + 2;
    ok(open_ticks <= limit && omx_loudness_rider_frozen(&g_lr), "the rider reads frozen through the silence and the room tone",
       open_ticks, limit);
    lr_track_reset(&t, &g_lr);
    lr_run(&g_lr, &g, 15.0, lr_amp(-33.0, sr), 0.0, &t);
    const double ret_peak = t.st_max;
    ok(t.st_max <= -22.5, "the tone returns: the output never passes the target + 0.5 LU", t.st_max, -22.5);

    /* -40 in: the range stops the gain at +6; -50 is under the gate and freezes at 0 */
    lr_src_init(&g, sr);
    lr_arm(&g_lr, sr, 6.0f);
    lr_run(&g_lr, &g, 15.0, lr_amp(-40.0, sr), 0.0, NULL);
    ok(fabsf(omx_loudness_rider_gain_db(&g_lr) - 6.0f) <= 0.01f, "-40 LUFS in: the gain stops at +6.00",
       omx_loudness_rider_gain_db(&g_lr), 6.0);
    lr_src_init(&g, sr);
    lr_arm(&g_lr, sr, 6.0f);
    lr_run(&g_lr, &g, 15.0, lr_amp(-50.0, sr), 0.0, NULL);
    ok(omx_loudness_rider_gain_db(&g_lr) == 0.0f && omx_loudness_rider_frozen(&g_lr), "-50 LUFS in, under the gate: frozen at 0",
       omx_loudness_rider_gain_db(&g_lr), 0.0);

    /* -23.5 in: inside the deadband, the gain stays at 0 and the output is the input, bit for bit */
    lr_src_init(&g, sr);
    lr_arm(&g_lr, sr, 6.0f);
    {
      const double a = lr_amp(-23.5, sr);
      uint32_t diff = 0u;
      float gmax = 0.0f;
      for (uint32_t o = 0, n = (uint32_t)sr * 15u; o < n; o += LR_Q) {
        lr_fill(&g, g_lr_l, g_lr_r, LR_Q, a, 0.0);
        memcpy(g_lr_il, g_lr_l, sizeof g_lr_l);
        memcpy(g_lr_ir, g_lr_r, sizeof g_lr_r);
        lr_block(&g_lr, g_lr_l, g_lr_r, LR_Q);
        diff += memcmp(g_lr_il, g_lr_l, sizeof g_lr_l) != 0 || memcmp(g_lr_ir, g_lr_r, sizeof g_lr_r) != 0;
        if (fabsf(omx_loudness_rider_gain_db(&g_lr)) > gmax) gmax = fabsf(omx_loudness_rider_gain_db(&g_lr));
      }
      ok(gmax <= 0.01f, "-23.5 LUFS in: the gain stays at 0.00", gmax, 0.01);
      ok(diff == 0u, "a gain at rest at 0 dB is the input, bit for bit", diff, 0);
    }

    /* +-3 LU every second around -33: no pumping */
    lr_src_init(&g, sr);
    lr_arm(&g_lr, sr, 12.0f);
    for (int sec = 0; sec < 40; sec++) {
      if (sec == 20) lr_track_reset(&t, &g_lr);
      lr_run(&g_lr, &g, 1.0, lr_amp(sec % 2 ? -36.0 : -30.0, sr), 0.0, sec >= 20 ? &t : NULL);
    }
    const float pp = t.gmax - t.gmin, gpump = omx_loudness_rider_gain_db(&g_lr);
    ok(gpump > 7.0f && gpump < 11.0f, "the alternating programme is ridden: its gain sits near +9", gpump, 9.0);
    printf("  mix_loudness_rider @ %6.0f Hz: -33 in -> %+.3f dB, short-term %.3f at 13 s, worst step %.5f dB/block, "
           "room hold %.4f dB, return peak %.3f, +-3 LU pumping %.3f dB p-p at %+.2f dB\n",
           (double)sr, (double)g33, st13, (double)worst_step, (double)(hi - lo), ret_peak, (double)pp, (double)gpump);
    ok(pp < 0.5f, "a programme alternating +-3 LU every second moves the gain under 0.5 dB p-p", pp, 0.5);

    /* the block cut changes no sample: the whole output hashed, FNV-1a over its bits */
    {
      static const uint32_t cuts[] = {1u, 64u, 441u, 1024u};
      static float L[2048], R[2048];
      uint64_t ref = 0u;
      float ref_gain = 0.0f;
      for (uint32_t c = 0; c < 4u; c++) {
        omx_loudness_rider_init(&g_lr2, sr, 2u, LR_TARGET, 12.0f, 12.0f, LR_SPEED, LR_HOLD, LR_GATE);
        lr_src_init(&g, sr);
        uint64_t h = 1469598103934665603ull;
        for (uint32_t o = 0, n = (uint32_t)sr * 3u; o < n; o += 2048u) {
          lr_fill(&g, L, R, 2048u, lr_amp(o < n / 2u ? -40.0 : -30.0, sr), 0.0);
          for (uint32_t k = 0; k < 2048u; k += cuts[c]) {
            const uint32_t m = 2048u - k < cuts[c] ? 2048u - k : cuts[c];
            omx_loudness_rider_run(&g_lr2, L + k, R + k, m);
          }
          const unsigned char *bytes[2] = {(const unsigned char *)L, (const unsigned char *)R};
          for (int leg = 0; leg < 2; leg++)
            for (uint32_t i = 0; i < sizeof L; i++) h = (h ^ bytes[leg][i]) * 1099511628211ull;
        }
        if (c == 0u) {
          ref = h;
          ref_gain = g_lr2.gain_db;
          ok(ref_gain > 1.0f, "the cut run rides: its gain moved", ref_gain, 1.0);
        } else
          ok(h == ref && g_lr2.gain_db == ref_gain, "one run cut into any blocks is the same output, bit for bit", cuts[c], 0);
      }
    }
  }
  expect_clean();
}
