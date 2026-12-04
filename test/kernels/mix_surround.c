// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>

#include <omxdsp/mix/omx_mix_coef.h>

/* ---- the surround law (mix/omx_pan_law.h ring layouts, surround
 * mains). The layouts: 5.1 is BS.775 (L −30, R +30, C 0, LFE, Ls −110, Rs +110), 7.1 is BS.2051
 * System I (sides ±90, rears ±150), in SMPTE slot order. At each of the nine oracle rates, one second
 * of a pad sweep (x = 1.1·sin(2π·3·i/sr), y = 1.1·cos(2π·5·i/sr), the clamp on the path) and of an
 * azimuth sweep at four spreads: the gains' power sums to 1 within 1e-6, no gain is inverted, the
 * LFE slot carries no geometry, and at spread 0 only an adjacent pair is live. At each speaker's own
 * azimuth with r = 1 that speaker carries all the power (exactly 1 through the ring, within 1e-6
 * through the pad); at the pad's centre every main speaker carries 1/n. The LFE send is one
 * coefficient, the same at every position, and it is post-fader: a fader 20 dB down moves it 20.0 dB,
 * a mute silences it. The downmix: a unit impulse on each leg, at each rate, through
 * omx_mixmatrix_dense() over the table's entries, lands in Lo, Ro and M at exactly that leg's BS.775
 * coefficient (clev −3.01 dB, slev −3.01/−4.50/−6.02 dB, M = g_mono·(Lo + Ro)), and the LFE leg
 * reads −999 dBFS in all three. A 1 kHz tone on Ls reads slev in Lo by its Goertzel power. -------- */

static const float MIX_SURR_RATES[OMX_ORACLE_FULL_RATES_COUNT] = OMX_ORACLE_FULL_RATES_INIT;

static double surr_dbfs(double v) { return v == 0.0 ? -999.0 : 20.0 * log10(fabs(v)); }

static double surr_goertzel_power(const float *x, uint32_t n, double f, double sr) {
  const double w = 2.0 * M_PI * f / sr, c = 2.0 * cos(w);
  double s1 = 0.0, s2 = 0.0;
  for (uint32_t i = 0; i < n; i++) {
    const double s0 = x[i] + c * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  return s1 * s1 + s2 * s2 - c * s1 * s2;
}

static void arm_mix_surround(void) {
  g_arm = "mix_surround";
  struct omx_pan_layout l51, l71, st, lcr;
  omx_pan_layout_5_1(&l51);
  omx_pan_layout_7_1(&l71);
  omx_pan_layout_stereo(&st);
  omx_pan_layout_lcr(&lcr, 0.5f);

  /* the layouts: SMPTE slots, the ruled azimuths */
  {
    static const float az51[6] = {-30.0f, 30.0f, 0.0f, 0.0f, -110.0f, 110.0f};
    static const float az71[8] = {-30.0f, 30.0f, 0.0f, 0.0f, -90.0f, 90.0f, -150.0f, 150.0f};
    ok(omx_pan_layout_speakers(&l51) == 6u && l51.n_ring == 5u && l51.lfe == 3, "5.1: six slots, five main, LFE at slot 3",
       omx_pan_layout_speakers(&l51), 6);
    ok(omx_pan_layout_speakers(&l71) == 8u && l71.n_ring == 7u && l71.lfe == 3, "7.1: eight slots, seven main, LFE at slot 3",
       omx_pan_layout_speakers(&l71), 8);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 6; i++) bad += l51.azimuth[i] != az51[i];
    ok(bad == 0, "5.1 azimuths are BS.775: L -30, R +30, C 0, Ls -110, Rs +110", bad, 0);
    bad = 0;
    for (uint32_t i = 0; i < 8; i++) bad += l71.azimuth[i] != az71[i];
    ok(bad == 0, "7.1 azimuths are BS.2051 System I: sides +-90, rears +-150", bad, 0);
    ok(omx_pan_layout_speakers(&st) == 2u && omx_pan_layout_speakers(&lcr) == 3u && st.n_ring == 0u && lcr.n_ring == 0u,
       "stereo and LCR stay axis layouts of 2 and 3 slots", omx_pan_layout_speakers(&lcr), 3);
    struct omx_pan_layout bad_l;
    static const float dup[4] = {-30.0f, 30.0f, 30.0f, 0.0f};
    ok(omx_pan_layout_ring(&bad_l, 4u, dup, 3) == -1 && bad_l.n_ring == 0u, "two speakers at one azimuth are refused", bad_l.n_ring, 0);
    static const float out_of_range[3] = {-30.0f, 30.0f, 270.0f};
    ok(omx_pan_layout_ring(&bad_l, 3u, out_of_range, -1) == -1, "an azimuth past 180 is refused", -1, -1);
    ok(omx_pan_layout_ring(&bad_l, 3u, az51, 7) == -1, "an LFE slot outside the slots is refused", -1, -1);
  }

  const struct omx_pan_layout *rings[2] = {&l51, &l71};
  static const float spreads[4] = {0.0f, 0.25f, 0.5f, 1.0f};

  /* each speaker's own azimuth, r = 1: that speaker carries all the power */
  for (int li = 0; li < 2; li++) {
    const struct omx_pan_layout *l = rings[li];
    const uint32_t ns = omx_pan_layout_speakers(l);
    uint32_t ring_not_one = 0, pad_not_one = 0;
    double worst_pad = 0.0;
    for (uint32_t s = 0; s < ns; s++) {
      if ((int)s == l->lfe) continue;
      float g[OMX_PAN_SPEAKERS_MAX];
      omx_pan_ring(l, l->azimuth[s], 0.0f, g);
      if (g[s] != 1.0f) ring_not_one++;
      const double rad = (double)l->azimuth[s] * M_PI / 180.0;
      omx_pan_surround_gains(l, (float)sin(rad), (float)cos(rad), 0.0f, 0.0f, g);
      const double e = fabs((double)g[s] * g[s] - 1.0);
      if (e > worst_pad) worst_pad = e;
      if (e > 1e-6) pad_not_one++;
    }
    ok(ring_not_one == 0, li ? "7.1: at each speaker's azimuth the ring gives it exactly 1" : "5.1: at each speaker's azimuth the ring gives it exactly 1",
       ring_not_one, 0);
    ok(pad_not_one == 0, li ? "7.1: the pad at each speaker's azimuth, r = 1, puts all the power there"
                            : "5.1: the pad at each speaker's azimuth, r = 1, puts all the power there",
       worst_pad, 1e-6);
    /* the pad's centre: an even spread */
    float g[OMX_PAN_SPEAKERS_MAX];
    omx_pan_surround_gains(l, 0.0f, 0.0f, 0.0f, 0.0f, g);
    uint32_t uneven = 0;
    for (uint32_t s = 0; s < ns; s++)
      if ((int)s != l->lfe && fabs((double)g[s] * g[s] - 1.0 / l->n_ring) > 1e-6) uneven++;
    ok(uneven == 0 && g[l->lfe] == 0.0f, "the pad's centre is 1/n of the power on every main speaker, none in the LFE", uneven, 0);
    /* divergence 1 at the edge is the even spread too */
    omx_pan_surround_gains(l, 1.0f, 0.0f, 1.0f, 0.0f, g);
    uneven = 0;
    for (uint32_t s = 0; s < ns; s++)
      if ((int)s != l->lfe && fabs((double)g[s] * g[s] - 1.0 / l->n_ring) > 1e-6) uneven++;
    ok(uneven == 0, "divergence 1 spreads a point source evenly", uneven, 0);
    /* hard left on the pad is -90: on 7.1 Ls alone; on 5.1 between L (-30) and Ls (-110) */
    omx_pan_surround_gains(l, -1.0f, 0.0f, 0.0f, 0.0f, g);
    if (li) {
      ok(fabs(g[4] - 1.0) < 1e-6, "7.1: the pad's left edge is Ls alone", g[4], 1.0);
    } else {
      const double th = (110.0 - 90.0) * (M_PI / 2.0) / 80.0; /* from Ls at -110, span 80 */
      ok(fabs(g[4] - cos(th)) < 1e-6 && fabs(g[0] - sin(th)) < 1e-6, "5.1: the pad's left edge splits Ls and L by cos/sin",
         g[4], cos(th));
    }
    /* the rear: on 5.1 the pair across 180 (Rs, Ls) equally; on 7.1 (Rrs, Lrs) */
    omx_pan_surround_gains(l, 0.0f, -1.0f, 0.0f, 0.0f, g);
    const uint32_t rl = li ? 6u : 4u, rr = li ? 7u : 5u;
    ok(fabs(g[rl] - M_SQRT1_2) < 1e-6 && fabs(g[rr] - M_SQRT1_2) < 1e-6, "the pad's rear edge is the rear pair at -3 dB each, across 180",
       g[rl], M_SQRT1_2);
  }

  for (uint32_t ri = 0; ri < OMX_ORACLE_FULL_RATES_COUNT; ri++) {
    const float sr = MIX_SURR_RATES[ri];
    const uint32_t n = (uint32_t)sr;
    uint32_t power_bad = 0, inverted = 0, stray = 0, lfe_geom = 0, lfe_moved = 0;
    double worst = 0.0;
    for (uint32_t i = 0; i < n; i++) {
      const float x = 1.1f * sinf((float)(2.0 * M_PI * 3.0 * (double)i / sr));
      const float y = 1.1f * cosf((float)(2.0 * M_PI * 5.0 * (double)i / sr));
      const float az = 200.0f * sinf((float)(2.0 * M_PI * 2.0 * (double)i / sr));
      for (int li = 0; li < 2; li++) {
        const struct omx_pan_layout *l = rings[li];
        const uint32_t ns = omx_pan_layout_speakers(l);
        for (uint32_t si = 0; si < 5; si++) {
          float g[OMX_PAN_SPEAKERS_MAX];
          if (si < 4) omx_pan_ring(l, az, spreads[si], g);
          else omx_pan_surround_gains(l, x, y, 0.3f, 0.5f, g);
          double p = 0.0;
          uint32_t live = 0;
          for (uint32_t k = 0; k < ns; k++) {
            if ((int)k == l->lfe) continue;
            p += (double)g[k] * g[k];
            if (g[k] < -1e-6f) inverted++;
            if (fabsf(g[k]) > 1e-6f) live++;
          }
          const double e = fabs(p - 1.0);
          if (e > worst) worst = e;
          if (e > 1e-6) power_bad++;
          if (si == 0 && live > 2u) stray++;
          if (si < 4 && g[l->lfe] != 0.0f) lfe_geom++;
          if (si == 4 && g[l->lfe] != 0.5f) lfe_moved++;
        }
      }
    }
    ok(power_bad == 0, "surround: the gains' power sums to 1 within 1e-6 at every position, spread and layout", worst, 1e-6);
    ok(inverted == 0, "surround: no gain is inverted", inverted, 0);
    ok(stray == 0, "surround: at spread 0 only an adjacent pair around the ring carries the source", stray, 0);
    ok(lfe_geom == 0, "surround: the position law puts nothing in the LFE", lfe_geom, 0);
    ok(lfe_moved == 0, "surround: the LFE send is the same coefficient at every position", lfe_moved, 0);

    /* the LFE send is post-fader: the strip's level scales it like every leg */
    {
      float g0[OMX_PAN_SPEAKERS_MAX], g20[OMX_PAN_SPEAKERS_MAX], gm[OMX_PAN_SPEAKERS_MAX];
      omx_mix_strip_surround_gains(&l71, 1, 1.0f, 1.0f, 0, 0.3f, 0.4f, 0.0f, 0.5f, g0);
      omx_mix_strip_surround_gains(&l71, 1, 1.0f, 0.1f, 0, 0.3f, 0.4f, 0.0f, 0.5f, g20);
      omx_mix_strip_surround_gains(&l71, 1, 1.0f, 1.0f, 1, 0.3f, 0.4f, 0.0f, 0.5f, gm);
      const double moved = surr_dbfs(g0[3]) - surr_dbfs(g20[3]);
      ok(fabs(surr_dbfs(g0[3]) - surr_dbfs(0.5)) < 1e-6, "LFE send 0.5 at unity fader reads -6.02 dB", surr_dbfs(g0[3]), surr_dbfs(0.5));
      ok(fabs(moved - 20.0) < 1e-4, "the LFE send follows the fader: 20.0 dB down with it", moved, 20.0);
      ok(gm[3] == 0.0f, "a muted strip sends nothing to the LFE", gm[3], 0.0);
      float ga[OMX_PAN_SPEAKERS_MAX];
      omx_mix_strip_surround_gains(&l71, 0, 1.0f, 1.0f, 0, 0.3f, 0.4f, 0.0f, 0.5f, ga);
      ok(ga[3] == 0.0f && ga[0] == 0.0f, "an unassigned strip sends nothing", ga[3], 0.0);
    }

    /* the downmix: a unit impulse on each leg through G = the table */
    static const float SLEV[OMX_PAN_SLEV_COUNT] = OMX_PAN_SLEV_INIT;
    static const double SLEV_DB[OMX_PAN_SLEV_COUNT] = {-3.0103, -4.5, -6.0206};
    const uint32_t nb = n / 100u; /* a 10 ms block */
    static float in_buf[OMX_PAN_SPEAKERS_MAX][1920], out_buf[3][1920];
    uint32_t coef_bad = 0, lfe_heard = 0, db_bad = 0;
    double worst_db = 0.0;
    for (int li = 0; li < 2; li++) {
      const struct omx_pan_layout *l = rings[li];
      const uint32_t ns = omx_pan_layout_speakers(l);
      for (uint32_t sv = 0; sv < OMX_PAN_SLEV_COUNT; sv++)
        for (uint32_t gm = 0; gm < 2; gm++) {
          const float g_mono = gm ? 0.70710678f : 0.5f;
          float lo[OMX_PAN_SPEAKERS_MAX], ro[OMX_PAN_SPEAKERS_MAX], m[OMX_PAN_SPEAKERS_MAX];
          if (omx_pan_downmix(l, sv, g_mono, lo, ro, m) != 0) {
            coef_bad++;
            continue;
          }
          float G[3 * OMX_PAN_SPEAKERS_MAX];
          for (uint32_t k = 0; k < ns; k++) {
            G[0 * ns + k] = lo[k];
            G[1 * ns + k] = ro[k];
            G[2 * ns + k] = m[k];
          }
          for (uint32_t leg = 0; leg < ns; leg++) {
            const float *inp[OMX_PAN_SPEAKERS_MAX];
            float *outp[3] = {out_buf[0], out_buf[1], out_buf[2]};
            for (uint32_t k = 0; k < ns; k++) {
              for (uint32_t i = 0; i < nb; i++) in_buf[k][i] = 0.0f;
              inp[k] = in_buf[k];
            }
            in_buf[leg][0] = 1.0f;
            omx_mixmatrix_dense(outp, inp, G, G, ns, 3u, nb);
            /* the BS.775 coefficient for this leg, by role */
            double want_lo = 0.0, want_ro = 0.0, want_db = 0.0;
            const double clev = M_SQRT1_2;
            switch (leg) {
              case 0: want_lo = 1.0; break;
              case 1: want_ro = 1.0; break;
              case 2: want_lo = want_ro = clev; want_db = -3.0103; break;
              case 3: break; /* LFE: excluded */
              case 4: case 6: want_lo = SLEV[sv]; want_db = SLEV_DB[sv]; break;
              case 5: case 7: want_ro = SLEV[sv]; want_db = SLEV_DB[sv]; break;
            }
            const double want_m = g_mono * (want_lo + want_ro);
            if ((double)out_buf[0][0] != (double)(float)want_lo || (double)out_buf[1][0] != (double)(float)want_ro ||
                fabs(out_buf[2][0] - want_m) > 1e-7)
              coef_bad++;
            for (uint32_t i = 1; i < nb; i++) coef_bad += out_buf[0][i] != 0.0f || out_buf[1][i] != 0.0f || out_buf[2][i] != 0.0f;
            if (leg == 3 && (surr_dbfs(out_buf[0][0]) != -999.0 || surr_dbfs(out_buf[1][0]) != -999.0 ||
                             surr_dbfs(out_buf[2][0]) != -999.0))
              lfe_heard++;
            if (want_db != 0.0) {
              const double got = surr_dbfs(leg == 5 || leg == 7 ? out_buf[1][0] : out_buf[0][0]);
              const double e = fabs(got - want_db);
              if (e > worst_db) worst_db = e;
              if (e > 1e-3) db_bad++;
            }
          }
        }
    }
    ok(coef_bad == 0, "downmix: an impulse on each leg lands at its BS.775 coefficient in Lo, Ro and M", coef_bad, 0);
    ok(lfe_heard == 0, "downmix: the LFE leg reads -999 dBFS in Lo, Ro and M", lfe_heard, 0);
    ok(db_bad == 0, "downmix: clev is -3.01 dB, slev -3.01/-4.50/-6.02 dB within 0.001 dB", worst_db, 1e-3);

    /* a 1 kHz tone on 5.1's Ls reads slev in Lo by its Goertzel power, and nothing in Ro */
    {
      float lo[OMX_PAN_SPEAKERS_MAX], ro[OMX_PAN_SPEAKERS_MAX], m[OMX_PAN_SPEAKERS_MAX];
      (void)omx_pan_downmix(&l51, OMX_PAN_SLEV_M4_5DB, 0.5f, lo, ro, m);
      static float tone[19200], ylo[19200], yro[19200];
      const uint32_t nt = n / 10u;
      for (uint32_t i = 0; i < nt; i++) tone[i] = 0.5f * sinf((float)(2.0 * M_PI * 1000.0 * (double)i / sr));
      for (uint32_t i = 0; i < nt; i++) {
        ylo[i] = lo[4] * tone[i];
        yro[i] = ro[4] * tone[i];
      }
      const double pin = surr_goertzel_power(tone, nt, 1000.0, sr);
      const double plo = surr_goertzel_power(ylo, nt, 1000.0, sr);
      const double pro = surr_goertzel_power(yro, nt, 1000.0, sr);
      ok(surr_dbfs(pin) > -60.0, "the tone is a signal (baseline)", 10.0 * log10(pin), -60.0);
      ok(fabs(10.0 * log10(plo / pin) + 4.5) < 1e-3, "a 1 kHz tone on Ls reads -4.50 dB in Lo", 10.0 * log10(plo / pin), -4.5);
      ok(pro == 0.0, "and nothing in Ro", pro, 0.0);
    }
  }

  {
    static const float SLEV[OMX_PAN_SLEV_COUNT] = OMX_PAN_SLEV_INIT;
    const float h = SLEV[OMX_PAN_SLEV_M3DB], clev = OMX_PAN_LCR_FOLD_CLEV;
    ok(memcmp(&h, &clev, sizeof h) == 0, "slev -3 dB is the same float as clev", h, clev);
    ok(fabs(20.0 * log10((double)SLEV[OMX_PAN_SLEV_M4_5DB]) + 4.5) < 1e-6, "slev -4.5 dB is 10^(-4.5/20)",
       20.0 * log10((double)SLEV[OMX_PAN_SLEV_M4_5DB]), -4.5);
    ok(SLEV[OMX_PAN_SLEV_M6DB] == 0.5f, "slev -6 dB is 1/2", SLEV[OMX_PAN_SLEV_M6DB], 0.5);
    float lo[OMX_PAN_SPEAKERS_MAX], ro[OMX_PAN_SPEAKERS_MAX], m[OMX_PAN_SPEAKERS_MAX];
    ok(omx_pan_downmix(&l51, OMX_PAN_SLEV_COUNT, 0.5f, lo, ro, m) == -1, "an slev outside the ruled three is refused", -1, -1);
    ok(omx_pan_downmix(&l51, 0, 0.0f, lo, ro, m) == -1, "a mono gain of 0 is refused", -1, -1);
    /* the LCR layout's downmix is the LCR fold: L, R at 1, C at clev into both */
    ok(omx_pan_downmix(&lcr, 0, 0.5f, lo, ro, m) == 0 && lo[0] == 1.0f && ro[0] == 0.0f && ro[1] == 1.0f && lo[2] == clev &&
           ro[2] == clev,
       "LCR's downmix is the LCR fold (C at clev into both)", lo[2], clev);
  }
  expect_clean();
}
