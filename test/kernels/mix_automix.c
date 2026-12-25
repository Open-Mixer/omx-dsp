// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>

#include <float.h>

#include <omx-dsp/mix/automix.h>

/* ---- gain-sharing automix in groups (mix/automix.h). At each of the nine oracle rates, the walk
 * as an engine runs it: 64-frame blocks, every member's gain read from the LAST block's powers (the
 * parity slot), ramped across the block like a fader, the detector on the member's contribution before
 * the automix gain; member k carries a sine near 500 + 40k Hz, placed on an exact bin of the measuring
 * window (a whole number of 50 ms of blocks, so every member is orthogonal to every other),
 * and each member's gain is MEASURED ON THE MIX by correlation with its own sine, never read off the
 * kernel. Detector 10 ms attack, 150 ms release, floor -80 dB (the defaults the console rules).
 *   N = 2, 8 and 64, one talker at -20 dBFS and the others at -60, the talker moved to every member in
 *   turn: the talker within 1 dB of unity and the total 10 log10 sum g^2 within 0.5 dB of 0 at every
 *   position; for N = 2 and 8 every other member within 0.5 dB of the closed form
 *   g_n^2 = p_n / (p_t + (N-1) p_n), once the last talker has had 2 s to fall;
 *   two equal talkers at -3.0 +- 0.3 dB each (the amplitude form reads -6.0);
 *   a weight of +6.02 dB (x4) on one of two equal talkers: -0.97 and -6.99 dB, +- 0.3;
 *   two groups with a talker each: each group's total within 0.5 dB of 0, independently;
 *   idle: every member dropped to digital silence, the group goes idle and in `hold` every gain stays
 *   within 0.01 dB of where it was for 10 s, and differs from `share` when the weights differ (a +6 dB
 *   member holds its weighted share), and `share` reaches -10 log10 N +- 0.1 dB; the detector's power
 *   is 0 or above the flush threshold in every block of the 10 s (no denormal);
 *   a member `off`, `manual` and `mute`: 1 bit for bit, 1 and 0, outside the sum;
 *   the override: the member it keeps is manual, every other is muted;
 *   the walk forward and reversed: every gain and power bit for bit (the parity read);
 *   on a constant square, the attack reaches 1 - 1/e in 10 ms and the release falls to 1/e in 150 ms;
 *   the skip's decay is the detector over silence within n ulp.
 * THE GATE GROUP (mode `gate`, a section's law: nothing shared), floor -50 dB:
 *   six members playing together at -20 dBFS each stay within 0.1 dB of unity, measured on the mix, where
 *   the same six in a `share` group sit at the closed form -10 log10 6 = -7.78 dB +- 0.1;
 *   one member stops: from the first block its power is at the floor, its gain reaches the floor's level
 *   in one release (ceil(release / block) blocks, +- 1), and every other member stays exactly 1;
 *   it plays again: back to exactly 1 within one attack (+ 2 blocks for the detector);
 *   the whole section stops: `hold` keeps every gain bit for bit where the group went idle for 2 s, the last
 *   member to stop at exactly 1 (the members' powers cross the floor a few blocks apart, so the first to
 *   cross have begun to fall: FOUND at 176.4 kHz), and `share` takes every one to the floor;
 *   a share group beside a gate group on the same walk: its every gain and power bit for bit what it is
 *   beside a share group.
 * FOUND building it: with a release of 150 ms toward digital silence, every power passes the floor
 * before the group is idle, so the shares the group holds at idle are the floor's (1/N for equal
 * weights), not the last talker's; `hold` keeps the last talker open only when the talker's own
 * power is cut to the floor at once. The law is the ruled one; the idle arms test what it does. --- */

#define AM_MAX 64u
#define AM_Q 64u
#define AM_ATTACK_MS 10.0f
#define AM_RELEASE_MS 150.0f
#define AM_FLOOR_DB (-80.0f)
#define AM_BASE_S 0.05 /* the measuring windows are whole multiples of this many seconds' blocks */
static const float AM_RATES[OMX_ORACLE_FULL_RATES_COUNT] = OMX_ORACLE_FULL_RATES_INIT;

struct am_sim {
  float sr;
  uint32_t n;
  float amp[AM_MAX];
  float w[AM_MAX];
  int mode[AM_MAX];
  int ovr[AM_MAX];
  int group[AM_MAX];
  int on[2], override[2], idle[2];
  int gmode[2]; /* each group's law, OMX_AUTOMIX_GROUP_SHARE or OMX_AUTOMIX_GROUP_GATE */
  struct omx_automix_glide gl;
  struct omx_automix_poles k;
  float floor_p;
  float p[2][AM_MAX];
  float g[AM_MAX];
  int slot;
  int reverse;
  double c[AM_MAX], s[AM_MAX], rc[AM_MAX], rs[AM_MAX];
  double num[AM_MAX], den[AM_MAX];
  int denormal;
  uint32_t idle_blocks[2];
  float mix[AM_Q];
  uint32_t base; /* blocks in one base window */
};
static struct am_sim g_am, g_am2;
static double g_am_worst_t, g_am_worst_total, g_am_worst_n; /* this rate's worst, for the summary line */
static float g_am_x[AM_MAX][AM_Q];

/* The poles at `sr`. omx_pole_from_time_ms() requires a rate the console declares (six of the nine);
 * at 32, 64 and 128 kHz the oracle runs the law anyway, and the only record those calls may leave is
 * that precondition, which is checked and cleared here. */
static struct omx_automix_poles am_poles(float sr) {
  const uint32_t before = omx_contract_log.count;
  const struct omx_automix_poles k = omx_automix_poles(AM_ATTACK_MS, AM_RELEASE_MS, sr);
  if (!omx_rate_is_declared(sr)) {
    uint32_t other = 0u;
    for (uint32_t i = before; i < omx_contract_log.count && i < OMX_CONTRACT_MAX; i++)
      other += strcmp(omx_contract_log.rec[i].token, "rate-is-declared") != 0;
    ok(other == 0u && omx_contract_log.count == before + 2u, "an undeclared rate leaves exactly its two rate records",
       omx_contract_log.count - before, 2);
    omx_contract_log.count = before;
  }
  return k;
}

static void am_setup(struct am_sim *m, float sr, uint32_t n) {
  memset(m, 0, sizeof *m);
  m->sr = sr;
  m->n = n;
  m->k = am_poles(sr);
  m->floor_p = omx_automix_floor(AM_FLOOR_DB);
  m->gl = omx_automix_glide(AM_ATTACK_MS, AM_RELEASE_MS, AM_FLOOR_DB, sr);
  m->on[0] = m->on[1] = 1;
  m->base = (uint32_t)(AM_BASE_S * (double)sr / AM_Q + 0.5);
  const double bin = (double)sr / ((double)m->base * AM_Q);
  for (uint32_t i = 0; i < n; i++) {
    const double f = bin * floor((500.0 + 40.0 * (double)i) / bin + 0.5), wv = 2.0 * M_PI * f / (double)sr;
    m->w[i] = 1.0f;
    m->mode[i] = OMX_AUTOMIX_AUTO;
    m->g[i] = 1.0f;
    m->c[i] = 1.0;
    m->s[i] = 0.0;
    m->rc[i] = cos(wv);
    m->rs[i] = sin(wv);
  }
}

static float am_db(float a) { return 20.0f * log10f(a); }

/* `blocks` blocks of the walk; the correlation of the mix with each member's sine is kept over the
 * last `measure` blocks (0 for none). */
static void am_run(struct am_sim *m, uint32_t blocks, uint32_t measure) {
  for (uint32_t i = 0; i < m->n; i++) m->num[i] = m->den[i] = 0.0;
  for (uint32_t b = 0; b < blocks; b++) {
    const float *prev = m->p[m->slot ^ 1];
    float *cur = m->p[m->slot];
    struct omx_automix_sum sum[2];
    omx_automix_sum_clear(&sum[0]);
    omx_automix_sum_clear(&sum[1]);
    /* the driver: each group's sum from the last block's powers, in member order */
    for (uint32_t i = 0; i < m->n; i++) {
      const int gr = m->group[i];
      if (omx_automix_role(m->mode[i], m->on[gr], m->override[gr], m->ovr[i]) == OMX_AUTOMIX_AUTO)
        omx_automix_sum_add(&sum[gr], prev[i], m->w[i], m->floor_p);
    }
    for (int gr = 0; gr < 2; gr++)
      if (sum[gr].members && !sum[gr].live) m->idle_blocks[gr]++;
    for (uint32_t i = 0; i < m->n; i++)
      for (uint32_t t = 0; t < AM_Q; t++) {
        g_am_x[i][t] = (float)(m->amp[i] * m->s[i]);
        const double c = m->c[i] * m->rc[i] - m->s[i] * m->rs[i];
        m->s[i] = m->s[i] * m->rc[i] + m->c[i] * m->rs[i];
        m->c[i] = c;
      }
    memset(m->mix, 0, sizeof m->mix);
    /* the walk: each member reads its own share, ramps it, then detects its contribution */
    for (uint32_t j = 0; j < m->n; j++) {
      const uint32_t i = m->reverse ? m->n - 1u - j : j;
      const int gr = m->group[i];
      const int role = omx_automix_role(m->mode[i], m->on[gr], m->override[gr], m->ovr[i]);
      const float g0 = m->g[i];
      const float g1 = m->gmode[gr] == OMX_AUTOMIX_GROUP_GATE
                           ? omx_automix_gate_gain(role, &sum[gr], prev[i], m->floor_p, m->idle[gr], &m->gl, AM_Q, g0)
                           : omx_automix_gain(role, &sum[gr], prev[i], m->w[i], m->floor_p, m->idle[gr], g0);
      for (uint32_t t = 0; t < AM_Q; t++) m->mix[t] += g_am_x[i][t] * (g0 + (g1 - g0) * (float)t / (float)AM_Q);
      m->g[i] = g1;
      cur[i] = omx_automix_detect(g_am_x[i], NULL, AM_Q, 1.0f, &m->k, prev[i]);
      if (cur[i] != 0.0f && cur[i] < FLT_MIN) m->denormal = 1;
    }
    m->slot ^= 1;
    if (b + measure >= blocks)
      for (uint32_t i = 0; i < m->n; i++)
        for (uint32_t t = 0; t < AM_Q; t++) {
          m->num[i] += (double)m->mix[t] * (double)g_am_x[i][t];
          m->den[i] += (double)g_am_x[i][t] * (double)g_am_x[i][t];
        }
  }
}

static float am_measured(const struct am_sim *m, uint32_t i) { return (float)(m->num[i] / m->den[i]); }
static uint32_t am_blocks(const struct am_sim *m, double seconds) { return (uint32_t)(seconds * (double)m->sr / AM_Q + 0.5); }
/* a measuring window: the whole number of base windows nearest `seconds` */
static uint32_t am_window(const struct am_sim *m, double seconds) {
  const uint32_t k = (uint32_t)(seconds / AM_BASE_S + 0.5);
  return (k ? k : 1u) * m->base;
}

static void am_talkers(struct am_sim *m, const float *seconds_per_pos, int closed_form) {
  const uint32_t n = m->n;
  const float a_t = 0.1f, a_n = 0.001f;
  uint32_t bad_t = 0u, bad_total = 0u, bad_n = 0u;
  double worst_t = 0.0, worst_total = 0.0, worst_n = 0.0;
  for (uint32_t pos = 0; pos < n; pos++) {
    for (uint32_t i = 0; i < n; i++) m->amp[i] = i == pos ? a_t : a_n;
    const uint32_t blocks = am_blocks(m, pos == 0u ? 2.0 * seconds_per_pos[0] : seconds_per_pos[0]);
    const uint32_t measure = am_window(m, (double)seconds_per_pos[1]);
    am_run(m, blocks, measure);
    double total = 0.0;
    for (uint32_t i = 0; i < n; i++) total += (double)am_measured(m, i) * am_measured(m, i);
    const double tdb = 10.0 * log10(total), gt = am_db(am_measured(m, pos));
    if (fabs(gt) > 1.0) bad_t++;
    if (fabs(tdb) > 0.5) {
      bad_total++;
      if (getenv("AM_DEBUG")) printf("debug: sr %g N %u pos %u total %.3f talker %.3f\n", m->sr, n, pos, tdb, gt);
    }
    if (fabs(gt) > fabs(worst_t)) worst_t = gt;
    if (fabs(tdb) > fabs(worst_total)) worst_total = tdb;
    if (closed_form) {
      const double pt = (double)a_t * a_t, pn = (double)a_n * a_n;
      const double want = 10.0 * log10(pn / (pt + (double)(n - 1u) * pn));
      for (uint32_t i = 0; i < n; i++) {
        if (i == pos) continue;
        const double d = am_db(am_measured(m, i)) - want;
        if (fabs(d) > 0.5) bad_n++;
        if (fabs(d) > fabs(worst_n)) worst_n = d;
      }
    }
  }
  if (fabs(worst_t) > fabs(g_am_worst_t)) g_am_worst_t = worst_t;
  if (fabs(worst_total) > fabs(g_am_worst_total)) g_am_worst_total = worst_total;
  if (fabs(worst_n) > fabs(g_am_worst_n)) g_am_worst_n = worst_n;
  ok(bad_t == 0u, "the talker is within 1 dB of unity, measured on the mix, at every position", worst_t, 1.0);
  ok(bad_total == 0u, "the total 10 log10 sum g^2 is within 0.5 dB of 0 at every position", worst_total, 0.5);
  if (closed_form) ok(bad_n == 0u, "every other member is within 0.5 dB of its closed-form share", worst_n, 0.5);
}

/* The gate group at `sr` (the header's THE GATE GROUP). Its floor is -50 dB, so a stopped member's power
 * reaches it in about a second of the 150 ms release. */
#define AM_GATE_FLOOR_DB (-50.0f)
static double g_am_gate_worst, g_am_share6;
static void am_gate_floor(struct am_sim *m) {
  m->floor_p = omx_automix_floor(AM_GATE_FLOOR_DB);
  m->gl = omx_automix_glide(AM_ATTACK_MS, AM_RELEASE_MS, AM_GATE_FLOOR_DB, m->sr);
}
static void am_gate(float sr) {
  const float floor_g = powf(10.0f, AM_GATE_FLOOR_DB / 20.0f);
  /* the tutti: six at -20 dBFS, gate against share */
  double share = 0.0, gate = 0.0;
  for (int mode = 0; mode < 2; mode++) {
    am_setup(&g_am, sr, 6u);
    am_gate_floor(&g_am);
    g_am.gmode[0] = mode ? OMX_AUTOMIX_GROUP_GATE : OMX_AUTOMIX_GROUP_SHARE;
    for (uint32_t i = 0; i < 6u; i++) g_am.amp[i] = 0.1f;
    am_run(&g_am, am_blocks(&g_am, 0.5), am_window(&g_am, 0.25));
    double worst = 0.0;
    for (uint32_t i = 0; i < 6u; i++) {
      const double d = am_db(am_measured(&g_am, i)) - (mode ? 0.0 : -10.0 * log10(6.0));
      if (fabs(d) > fabs(worst)) worst = d;
    }
    if (mode) gate = worst;
    else share = am_db(am_measured(&g_am, 0));
    ok(fabs(worst) <= 0.1, mode ? "gate: six playing together each stay within 0.1 dB of unity, measured on the mix"
                                : "share: the same six sit at -10 log10 6 = -7.78 dB each, +- 0.1", worst, 0.1);
  }
  if (fabs(gate) > fabs(g_am_gate_worst)) g_am_gate_worst = gate;
  g_am_share6 = share;

  /* one member stops, then plays again; the other five stay exactly 1 */
  am_setup(&g_am, sr, 6u);
  am_gate_floor(&g_am);
  g_am.gmode[0] = OMX_AUTOMIX_GROUP_GATE;
  for (uint32_t i = 0; i < 6u; i++) g_am.amp[i] = 0.1f;
  am_run(&g_am, am_blocks(&g_am, 0.3), 0u);
  g_am.amp[5] = 0.0f;
  uint32_t guard = am_blocks(&g_am, 5.0), to_floor = 0u, others = 0u;
  while (g_am.p[g_am.slot ^ 1][5] > g_am.floor_p && guard--) {
    am_run(&g_am, 1u, 0u);
    for (uint32_t i = 0; i < 5u; i++) others += g_am.g[i] != 1.0f;
  }
  ok(g_am.p[g_am.slot ^ 1][5] <= g_am.floor_p, "a stopped member's power reaches the floor", g_am.p[g_am.slot ^ 1][5], g_am.floor_p);
  while (g_am.g[5] > floor_g * 1.0001f && to_floor < am_blocks(&g_am, 1.0)) {
    am_run(&g_am, 1u, 0u);
    to_floor++;
    for (uint32_t i = 0; i < 5u; i++) others += g_am.g[i] != 1.0f;
  }
  const uint32_t want = (uint32_t)ceil(AM_RELEASE_MS * 1e-3 * (double)sr / AM_Q);
  ok(to_floor + 1u >= want && to_floor <= want + 1u, "a resting member reaches the floor in one release, +- 1 block", to_floor, want);
  ok(fabsf(am_db(g_am.g[5]) - AM_GATE_FLOOR_DB) <= 0.01f, "and stops at the floor's level", am_db(g_am.g[5]), AM_GATE_FLOOR_DB);
  am_run(&g_am, am_blocks(&g_am, 0.5), 0u);
  ok(fabsf(am_db(g_am.g[5]) - AM_GATE_FLOOR_DB) <= 0.01f, "and stays there while it rests", am_db(g_am.g[5]), AM_GATE_FLOOR_DB);
  g_am.amp[5] = 0.1f;
  uint32_t to_unity = 0u;
  while (g_am.g[5] != 1.0f && to_unity < am_blocks(&g_am, 1.0)) {
    am_run(&g_am, 1u, 0u);
    to_unity++;
  }
  const uint32_t up = (uint32_t)ceil(AM_ATTACK_MS * 1e-3 * (double)sr / AM_Q) + 2u;
  ok(g_am.g[5] == 1.0f && to_unity <= up, "it plays again: exactly unity within one attack, + 2 blocks", to_unity, up);
  ok(others == 0u, "while it stops and starts, every other member stays exactly 1: nothing is shared", others, 0);

  /* the whole section stops: hold keeps the last gains, share lets every member fall */
  for (int idle = 0; idle < 2; idle++) {
    am_setup(&g_am, sr, 6u);
    am_gate_floor(&g_am);
    g_am.gmode[0] = OMX_AUTOMIX_GROUP_GATE;
    g_am.idle[0] = idle;
    for (uint32_t i = 0; i < 6u; i++) g_am.amp[i] = 0.1f;
    am_run(&g_am, am_blocks(&g_am, 0.3), 0u);
    for (uint32_t i = 0; i < 6u; i++) g_am.amp[i] = 0.0f;
    g_am.idle_blocks[0] = 0u;
    uint32_t wait = am_blocks(&g_am, 5.0);
    while (g_am.idle_blocks[0] == 0u && wait--) am_run(&g_am, 1u, 0u);
    float at[6], top = 0.0f;
    memcpy(at, g_am.g, sizeof at);
    for (uint32_t i = 0; i < 6u; i++) top = at[i] > top ? at[i] : top;
    am_run(&g_am, am_blocks(&g_am, 2.0), 0u);
    uint32_t bad = 0u;
    for (uint32_t i = 0; i < 6u; i++)
      bad += idle == OMX_AUTOMIX_IDLE_HOLD ? g_am.g[i] != at[i] : fabsf(am_db(g_am.g[i]) - AM_GATE_FLOOR_DB) > 0.01f;
    if (idle == OMX_AUTOMIX_IDLE_HOLD) {
      ok(g_am.idle_blocks[0] > 0u && bad == 0u, "gate, idle hold: every gain stays bit for bit where the section went idle, 2 s", bad, 0);
      ok(top == 1.0f, "and the last member to stop is held open at exactly 1", top, 1.0);
    } else
      ok(g_am.idle_blocks[0] > 0u && bad == 0u, "gate, idle share: the stopped section falls to the floor, every member", bad, 0);
  }

  /* a share group beside a gate group: bit for bit what it is beside a share group */
  am_setup(&g_am, sr, 8u);
  am_setup(&g_am2, sr, 8u);
  am_gate_floor(&g_am);
  am_gate_floor(&g_am2);
  for (uint32_t i = 0; i < 8u; i++) g_am.group[i] = g_am2.group[i] = i >= 4u;
  g_am.gmode[1] = OMX_AUTOMIX_GROUP_GATE;
  g_am2.gmode[1] = OMX_AUTOMIX_GROUP_SHARE;
  uint32_t diff = 0u, moved = 0u;
  for (uint32_t b = 0; b < am_blocks(&g_am, 0.6); b++) {
    for (uint32_t i = 0; i < 8u; i++) g_am.amp[i] = g_am2.amp[i] = (b / 40u) % 4u == i % 4u ? 0.1f : 0.003f * (float)(i + 1u);
    am_run(&g_am, 1u, 0u);
    am_run(&g_am2, 1u, 0u);
    diff += memcmp(g_am.g, g_am2.g, 4u * sizeof(float)) != 0 || memcmp(g_am.p[0], g_am2.p[0], 4u * sizeof(float)) != 0 ||
            memcmp(g_am.p[1], g_am2.p[1], 4u * sizeof(float)) != 0;
    moved += memcmp(g_am.g + 4, g_am2.g + 4, 4u * sizeof(float)) != 0;
  }
  ok(diff == 0u, "a share group beside a gate group: every gain and power bit for bit", diff, 0);
  ok(moved > 0u, "and the gate group beside it does run its own law (the control)", moved, 1);
}

static void arm_mix_automix(void) {
  g_arm = "mix_automix";
  for (uint32_t r = 0; r < OMX_ORACLE_FULL_RATES_COUNT; r++) {
    const float sr = AM_RATES[r];
    g_am_worst_t = g_am_worst_total = g_am_worst_n = 0.0;

    /* the talker moved to every member: 2 s a position for the closed form, 0.6 s at N = 64 */
    static const float long_pos[2] = {2.0f, 0.25f}, short_pos[2] = {0.6f, 0.2f};
    am_setup(&g_am, sr, 2u);
    am_talkers(&g_am, long_pos, 1);
    am_setup(&g_am, sr, 8u);
    am_talkers(&g_am, long_pos, 1);
    am_setup(&g_am, sr, 64u);
    am_talkers(&g_am, short_pos, 0);

    /* two equal talkers: -3 dB each, the power form */
    am_setup(&g_am, sr, 2u);
    g_am.amp[0] = g_am.amp[1] = 0.1f;
    am_run(&g_am, am_blocks(&g_am, 0.5), am_window(&g_am, 0.25));
    const float e0 = am_db(am_measured(&g_am, 0)), e1 = am_db(am_measured(&g_am, 1));
    ok(fabsf(e0 + 3.0f) <= 0.3f && fabsf(e1 + 3.0f) <= 0.3f, "two equal talkers sit at -3.0 dB each", e0, -3.0);

    /* a weight of x4 on one of two equal talkers */
    am_setup(&g_am, sr, 2u);
    g_am.amp[0] = g_am.amp[1] = 0.1f;
    g_am.w[0] = omx_automix_weight(10.0f * log10f(4.0f));
    am_run(&g_am, am_blocks(&g_am, 0.5), am_window(&g_am, 0.25));
    const float w0 = am_db(am_measured(&g_am, 0)), w1 = am_db(am_measured(&g_am, 1));
    ok(fabsf(w0 + 0.97f) <= 0.3f && fabsf(w1 + 6.99f) <= 0.3f, "a +6 dB weight: -0.97 and -6.99 dB", w0, w1);

    /* two groups, a talker in each, independent */
    am_setup(&g_am, sr, 8u);
    for (uint32_t i = 0; i < 8u; i++) {
      g_am.group[i] = i >= 4u;
      g_am.amp[i] = 0.001f;
    }
    g_am.amp[1] = 0.1f;
    g_am.amp[6] = 0.03f;
    am_run(&g_am, am_blocks(&g_am, 0.5), am_window(&g_am, 0.25));
    double ta = 0.0, tb = 0.0;
    for (uint32_t i = 0; i < 8u; i++) {
      const double gg = (double)am_measured(&g_am, i) * am_measured(&g_am, i);
      if (i < 4u) ta += gg;
      else tb += gg;
    }
    ok(fabs(10.0 * log10(ta)) <= 0.5 && fabs(10.0 * log10(tb)) <= 0.5, "each group's total is 0 dB on its own",
       10.0 * log10(ta), 10.0 * log10(tb));
    ok(am_db(am_measured(&g_am, 6)) > -1.0f, "a quieter talker in its own group still takes its group", am_db(am_measured(&g_am, 6)), -1.0);

    /* idle: hold keeps the gains, share spreads them; no denormal in 10 s of silence */
    for (int idle = 0; idle < 2; idle++) {
      am_setup(&g_am, sr, 8u);
      g_am.idle[0] = idle;
      for (uint32_t i = 0; i < 8u; i++) g_am.amp[i] = 0.001f;
      g_am.amp[0] = 0.1f;
      g_am.w[3] = omx_automix_weight(6.0f);
      am_run(&g_am, am_blocks(&g_am, 0.5), 0u);
      ok(g_am.idle_blocks[0] <= 1u, "a talking group is idle only in its first block, before any power", g_am.idle_blocks[0], 1);
      g_am.idle_blocks[0] = 0u;
      for (uint32_t i = 0; i < 8u; i++) g_am.amp[i] = 0.0f;
      /* until the group goes idle */
      uint32_t guard = am_blocks(&g_am, 10.0);
      while (g_am.idle_blocks[0] == 0u && guard--) am_run(&g_am, 1u, 0u);
      ok(g_am.idle_blocks[0] > 0u, "digital silence takes the group idle", (double)g_am.idle_blocks[0], 1.0);
      am_run(&g_am, 1u, 0u);
      float at[8];
      memcpy(at, g_am.g, sizeof at);
      float drift = 0.0f;
      for (uint32_t b = 0, nb = am_blocks(&g_am, 10.0); b < nb; b++) {
        am_run(&g_am, 1u, 0u);
        for (uint32_t i = 0; i < 8u; i++) {
          const float d = fabsf(am_db(g_am.g[i]) - am_db(at[i]));
          if (d > drift) drift = d;
        }
      }
      if (idle == OMX_AUTOMIX_IDLE_HOLD) {
        ok(drift <= 0.01f, "hold: every gain stays within 0.01 dB of where it went idle, for 10 s", drift, 0.01);
        ok(fabsf(am_db(g_am.g[3]) - am_db(g_am.g[1])) > 3.0f, "hold keeps the weighted share, not 1/N",
           am_db(g_am.g[3]) - am_db(g_am.g[1]), 3.0);
      } else {
        float worst = 0.0f;
        for (uint32_t i = 0; i < 8u; i++) {
          const float d = fabsf(am_db(g_am.g[i]) + 10.0f * log10f(8.0f));
          if (d > worst) worst = d;
        }
        ok(worst <= 0.1f, "share: every member at -10 log10 N", worst, 0.1);
      }
      ok(!g_am.denormal, "the detector holds no denormal through 10 s of digital silence", g_am.denormal, 0);
    }

    /* off, manual, mute; the override */
    am_setup(&g_am, sr, 4u);
    for (uint32_t i = 0; i < 4u; i++) g_am.amp[i] = 0.05f;
    g_am.mode[0] = OMX_AUTOMIX_OFF;
    g_am.mode[1] = OMX_AUTOMIX_MANUAL;
    g_am.mode[2] = OMX_AUTOMIX_MUTE;
    am_run(&g_am, am_blocks(&g_am, 0.3), am_window(&g_am, 0.1));
    ok(g_am.g[0] == 1.0f && am_measured(&g_am, 0) > 0.9999f && g_am.g[1] == 1.0f && am_measured(&g_am, 1) > 0.9999f,
       "off and manual are unity", am_measured(&g_am, 0), 1.0);
    ok(g_am.g[2] == 0.0f && fabsf(am_measured(&g_am, 2)) < 1e-6f, "mute is silent", am_measured(&g_am, 2), 0.0);
    ok(fabsf(am_db(am_measured(&g_am, 3))) <= 0.05f, "the one auto member, alone in the sum, is unity", am_db(am_measured(&g_am, 3)), 0.0);
    g_am.override[0] = 1;
    g_am.ovr[3] = 1;
    g_am.mode[2] = OMX_AUTOMIX_AUTO;
    am_run(&g_am, 2u, 1u);
    ok(g_am.g[3] == 1.0f && g_am.g[2] == 0.0f && g_am.g[1] == 0.0f && g_am.g[0] == 1.0f,
       "the override keeps its member open and mutes every other member", g_am.g[2], 0.0);

    /* an off member is the input bit for bit: g == 1 exactly, so x * g == x */
    {
      float x[AM_Q], y[AM_Q];
      for (uint32_t t = 0; t < AM_Q; t++) {
        x[t] = rnd(-1.0f, 1.0f);
        y[t] = x[t] * omx_automix_gain(OMX_AUTOMIX_OFF, NULL, 0.0f, 1.0f, 0.0f, 0, 0.3f);
      }
      ok(memcmp(x, y, sizeof x) == 0, "an off member's audio is untouched, bit for bit", 0, 0);
    }

    /* forward and reversed: the same mix, bit for bit */
    am_setup(&g_am, sr, 8u);
    am_setup(&g_am2, sr, 8u);
    g_am2.reverse = 1;
    uint32_t diff = 0u;
    for (uint32_t b = 0; b < am_blocks(&g_am, 0.4); b++) {
      for (uint32_t i = 0; i < 8u; i++) g_am.amp[i] = g_am2.amp[i] = (b / 60u) % 8u == i ? 0.1f : 0.002f * (float)(i + 1u);
      am_run(&g_am, 1u, 0u);
      am_run(&g_am2, 1u, 0u);
      diff += memcmp(g_am.g, g_am2.g, 8u * sizeof(float)) != 0 || memcmp(g_am.p, g_am2.p, sizeof g_am.p) != 0;
    }
    ok(diff == 0u, "the walk forward and reversed gives every gain and power, bit for bit", diff, 0);

    /* the detector's two times on a constant square: one attack time up, one release time down */
    {
      const struct omx_automix_poles k = am_poles(sr);
      static float one[8192];
      for (uint32_t i = 0; i < 8192u; i++) one[i] = 1.0f;
      const uint32_t ta = (uint32_t)(AM_ATTACK_MS * 1e-3f * sr + 0.5f), tr = (uint32_t)(AM_RELEASE_MS * 1e-3f * sr + 0.5f);
      const float up = omx_automix_detect(one, NULL, ta, 1.0f, &k, 0.0f);
      float down = 1.0f;
      for (uint32_t o = 0; o < tr; o += 8192u) {
        float z[8192];
        memset(z, 0, sizeof z);
        down = omx_automix_detect(z, NULL, tr - o < 8192u ? tr - o : 8192u, 1.0f, &k, down);
      }
      ok(fabsf(up - (1.0f - expf(-1.0f))) <= 0.01f, "the attack reaches 1 - 1/e of a step in its time", up, 1.0f - expf(-1.0f));
      ok(fabsf(down - expf(-1.0f)) <= 0.01f, "the release falls to 1/e in its time", down, expf(-1.0f));
    }

    printf("  mix_automix @ %6.0f Hz: talker worst %+.3f dB, total worst %+.4f dB, others worst %+.3f dB off the closed form\n",
           (double)sr, g_am_worst_t, g_am_worst_total, g_am_worst_n);

    g_am_gate_worst = 0.0;
    am_gate(sr);
    printf("  mix_automix @ %6.0f Hz: six-member tutti, gate worst %+.4f dB off unity, share %+.3f dB each\n", (double)sr,
           g_am_gate_worst, g_am_share6);

    /* the skip's decay against the detector over silence */
    {
      const struct omx_automix_poles k = am_poles(sr);
      float z[1024];
      memset(z, 0, sizeof z);
      static const uint32_t ns[] = {32u, 64u, 256u, 1024u};
      for (uint32_t c = 0; c < 4u; c++) {
        const float ref = omx_automix_detect(z, NULL, ns[c], 1.0f, &k, 0.01f);
        const float got = omx_automix_decay(0.01f, &k, ns[c]);
        ok(fabsf(got - ref) <= (float)ns[c] * FLT_EPSILON * ref, "the skip's decay is the detector over silence, within n ulp", got, ref);
      }
    }
  }
  /* the readings */
  struct omx_automix_reading rd = {0.0f, 0.0f, 0u};
  omx_automix_reading_add(&rd, sqrtf(0.5f));
  omx_automix_reading_add(&rd, sqrtf(0.5f));
  ok(fabsf(omx_automix_total_db(&rd)) < 1e-5f && fabsf(omx_automix_open_mics(&rd) - 2.0f) < 1e-5f,
     "two equal talkers: total 0 dB, two open microphones", omx_automix_open_mics(&rd), 2.0);
  ok(omx_automix_gain_db(0.0f) == OMX_AUTOMIX_GAIN_DB_FLOOR && fabsf(omx_automix_gain_db(0.5f) + 6.0206f) < 1e-3f,
     "the gain reading: 20 log10 g, the floor for 0", omx_automix_gain_db(0.5f), -6.0206);
  /* the floor is the declaration's -120 (data/kernels/automix.json), written here as the literal: a gain of 0 reads it,
   * and a gain whose 20 log10 is far below it (1e-9 is -180) is clamped to it, never below */
  ok(OMX_AUTOMIX_GAIN_DB_FLOOR == -120 && omx_automix_gain_db(0.0f) == -120.0f && omx_automix_gain_db(1e-9f) == -120.0f,
     "the gain reading's floor is the declared -120 dB, for 0 and below", omx_automix_gain_db(1e-9f), -120.0);
  expect_clean();
}
