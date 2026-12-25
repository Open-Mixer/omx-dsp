// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/*
 * debleed-render.c — the bleed suppressor (fx/debleed_instance.h) over recorded tracks, offline, exactly as a host
 * runs it: the target and up to eight references as raw little-endian float32 mono files at one rate, handed in
 * blocks of 256 frames, the output written as raw float32 and moved earlier by the latency, so it lines up with
 * the target. Contracts off, release flags. On stderr: the frames, the latency, the CPU time per second of audio,
 * the block time's p50 and p99 (ns per hop of B), and the mean of each readout.
 *
 *   debleed-render [options] <rate> <out.f32> <target.f32> [<ref.f32> ...]
 *     --block 128|256   the analysis block (default the kernel's, 128)
 *     --depth <dB>      depthDb (default -12)        --sensitivity <x>  (default 1.5)
 *     --protect <dB>    protectDb (default 9)        --tail <s>         roomTailS (default 0.8)
 *     --speed <x>       learnSpeed (default 0.2)     --freeze <dB>      freezeDb (default 10)
 *     --mix <pct>       mixPct (default 100)         --cancel           the waveform canceller on
 *     --hold            learn: hold                  --warm <target.f32> [<ref.f32> ...] --   run these first, the
 *                                                     output discarded and the model kept (the evaluation's warm A -> B)
 *
 * Exit 0 rendered; 1 a file that cannot be read or written; 2 usage.
 */
#include <omx-dsp/fx/debleed_instance.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define HOP 256u

static float *slurp(const char *p, uint32_t *n) {
  FILE *f = fopen(p, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  const long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  float *x = malloc((size_t)sz + 4u);
  if (!x || fread(x, 1, (size_t)sz, f) != (size_t)sz) {
    fclose(f);
    free(x);
    return NULL;
  }
  fclose(f);
  *n = (uint32_t)(sz / 4);
  return x;
}

static double now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static int cmpd(const void *a, const void *b) {
  const double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

static OmxDebleedInstance g_s;

/* run target and refs through the instance in hops; `out` may be NULL (a warm run) */
static void render(const float *t, float *const *refs, uint32_t k, uint32_t n, float *out, double *ns, uint32_t *nns,
                   double sums[3]) {
  static float scratch[HOP];
  const float *r[OMX_DEBLEED_INSTANCE_REFS];
  for (uint32_t o = 0; o < n; o += HOP) {
    const uint32_t m = n - o < HOP ? n - o : HOP;
    for (uint32_t j = 0; j < k; j++) r[j] = refs[j] + o;
    const double t0 = now_ns();
    omx_debleed_instance_run(&g_s, t + o, r, k, out ? out + o : scratch, m);
    const double dt = now_ns() - t0;
    if (ns) ns[(*nns)++] = dt;
    if (sums) {
      sums[0] += omx_debleed_instance_reduction_db(&g_s);
      sums[1] += omx_debleed_instance_bleed_db(&g_s);
      sums[2] += omx_debleed_instance_learning_bands(&g_s);
    }
  }
}

static int usage(void) {
  fprintf(stderr, "usage: debleed-render [options] <rate> <out.f32> <target.f32> [<ref.f32> ...] (see the header)\n");
  return 2;
}

int main(int argc, char **argv) {
  float depth = -12.0f, sens = 1.5f, protect = 9.0f, tail = 0.8f, speed = 0.2f, freeze = 10.0f, mix = 100.0f;
  int block = (int)OMX_DEBLEED_BLOCKS_DEFAULT, cancel = 0, hold = 0;
  const char *warm[1 + OMX_DEBLEED_INSTANCE_REFS];
  uint32_t nwarm = 0;
  int a = 1;
  for (; a < argc && argv[a][0] == '-' && argv[a][1] == '-'; a++) {
    const char *o = argv[a];
    if (!strcmp(o, "--cancel")) cancel = 1;
    else if (!strcmp(o, "--hold")) hold = 1;
    else if (!strcmp(o, "--warm")) {
      for (a++; a < argc && strcmp(argv[a], "--") && nwarm < 1u + OMX_DEBLEED_INSTANCE_REFS; a++) warm[nwarm++] = argv[a];
    } else if (a + 1 < argc) {
      const float v = strtof(argv[++a], NULL);
      if (!strcmp(o, "--block")) block = v == 128.0f ? 0 : 1;
      else if (!strcmp(o, "--depth")) depth = v;
      else if (!strcmp(o, "--sensitivity")) sens = v;
      else if (!strcmp(o, "--protect")) protect = v;
      else if (!strcmp(o, "--tail")) tail = v;
      else if (!strcmp(o, "--speed")) speed = v;
      else if (!strcmp(o, "--freeze")) freeze = v;
      else if (!strcmp(o, "--mix")) mix = v;
      else return usage();
    } else return usage();
  }
  if (argc - a < 3 || argc - a > 2 + 1 + (int)OMX_DEBLEED_INSTANCE_REFS) return usage();
  const float sr = strtof(argv[a], NULL);
  const char *outp = argv[a + 1];
  const uint32_t k = (uint32_t)(argc - a - 3);
  if (!omx_debleed_instance_init(&g_s, sr)) {
    fprintf(stderr, "debleed-render: %g Hz is not a rate of the oracle set\n", (double)sr);
    return 2;
  }
  omx_debleed_instance_resolve(&g_s, 0, depth, sens, protect, tail, speed, freeze, block, hold, 0, mix, cancel);
  if (nwarm) {
    uint32_t wn = 0, m = 0;
    float *wt = slurp(warm[0], &wn), *wr[OMX_DEBLEED_INSTANCE_REFS];
    if (!wt) { fprintf(stderr, "debleed-render: cannot read %s\n", warm[0]); return 1; }
    for (uint32_t j = 0; j + 1 < nwarm; j++) {
      wr[j] = slurp(warm[j + 1], &m);
      if (!wr[j] || m < wn) { fprintf(stderr, "debleed-render: cannot read %s, or it is short\n", warm[j + 1]); return 1; }
    }
    render(wt, wr, nwarm - 1u, wn, NULL, NULL, NULL, NULL);
    fprintf(stderr, "warm: %u frames, %u references\n", wn, nwarm - 1u);
  }
  uint32_t n = 0, m = 0;
  float *t = slurp(argv[a + 2], &n), *refs[OMX_DEBLEED_INSTANCE_REFS];
  if (!t) { fprintf(stderr, "debleed-render: cannot read %s\n", argv[a + 2]); return 1; }
  for (uint32_t j = 0; j < k; j++) {
    refs[j] = slurp(argv[a + 3 + j], &m);
    if (!refs[j] || m < n) { fprintf(stderr, "debleed-render: cannot read %s, or it is short\n", argv[a + 3 + j]); return 1; }
  }
  const uint32_t lat = omx_debleed_instance_latency(&g_s);
  float *out = calloc((size_t)n + lat, sizeof(float));
  float *tp = calloc((size_t)n + lat, sizeof(float)), *rp[OMX_DEBLEED_INSTANCE_REFS];
  memcpy(tp, t, (size_t)n * sizeof(float));
  for (uint32_t j = 0; j < k; j++) {
    rp[j] = calloc((size_t)n + lat, sizeof(float));
    memcpy(rp[j], refs[j], (size_t)n * sizeof(float));
  }
  double *ns = malloc(sizeof(double) * ((n + lat) / HOP + 2u)), sums[3] = {0};
  uint32_t nns = 0;
  const double t0 = now_ns();
  render(tp, rp, k, n + lat, out, ns, &nns, sums);
  const double cpu = (now_ns() - t0) * 1e-9;
  FILE *f = fopen(outp, "wb");
  if (!f || fwrite(out + lat, sizeof(float), n, f) != n) { fprintf(stderr, "debleed-render: cannot write %s\n", outp); return 1; }
  fclose(f);
  qsort(ns, nns, sizeof(double), cmpd);
  const double hop_ns = (double)OMX_DEBLEED_INSTANCE_BLOCK_FRAMES[block] / (double)HOP;
  fprintf(stderr,
          "frames %u, refs %u, latency %u frames, cpu %.4f s per s of audio, run(256) p50 %.0f ns p99 %.0f ns (%.0f ns per B), "
          "mean reductionDb %.2f, bleedDb %.1f, learningBands %.2f\n",
          n, k, lat, cpu / ((double)n / (double)sr), ns[nns / 2], ns[(nns * 99) / 100], ns[nns / 2] * hop_ns,
          sums[0] / nns, sums[1] / nns, sums[2] / nns);
  return 0;
}
