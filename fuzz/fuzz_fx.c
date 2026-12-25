// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>

/* libFuzzer harness: the instance face of every effect (include/omx-dsp/fx/, each <kernel>_instance.h), and
 * the generic face (fx/face.h) over each kernel that has no hand-written one, align and idelay:
 * the code a host's audio callback runs: init at a rate, resolve the control ports, run a block.
 *
 * Input:  [0]     which effect (modulo the table below)
 *         [1]     bit 0: the rate is any rate from 8 to 768 kHz (u16 over that span, so
 *                 22050 and 11025 are as reachable as 48000: the faces refuse what is off the
 *                 oracle grid) rather than one of the nine the grid lists; bit 1: the blocks
 *                 are HOSTILE (any float word per sample); bits 2..4: a finite block's
 *                 loudness (fuzz_block)
 *         [2..]   the rate's two bytes (when bit 0 of [1] is set, else one byte picking from the
 *                 grid), then steps until the input ends or eight have run: a u8 whose bit 0 is
 *                 bypass, the effect's control ports in resolve's order (each a raw float or
 *                 int word: any value a host can put on a port), a u16 block length (1..512
 *                 frames, modulo) and the two channels' samples (fuzz_block).
 *
 * Two instances of the effect take the same calls: A runs each block IN PLACE (out == in, the
 * aliasing every face documents as safe), B copies it out of place. When the blocks are hostile a
 * third, T, takes them with 0 in the place of every word that no sound can be (sample.h), while the
 * effect is on.
 *
 * Properties, each an abort():
 *   - two inits at one rate answer the same, and an init takes exactly the rates its face owes a
 *     yes (the oracle grid, or any rate above the face's own floor), by the harness's own rule;
 *   - a refused init leaves run() the identity, bit for bit, whatever the ports say;
 *   - no contract the library states is broken, on any port value or block (the ledger of
 *     omx_contract.h stays empty);
 *   - an instance gives finite samples back at every port value, unless it is bypassed and took others;
 *   - while the effect is on a word that no sound can be counts as 0: A sounds as T does, bit for bit;
 *   - bypassed, and past the frames it may take to change over, an instance hands its block on, bit for bit,
 *     whatever is in it;
 *   - ALIASING IS SAFE: A's in-place output equals B's out-of-place output, bit for bit;
 */
#define OMX_CONTRACT_STORAGE 1
#include "fuzz.h"

#include <omx-dsp/fx/balancer_instance.h>
#include <omx-dsp/fx/chorus_instance.h>
#include <omx-dsp/fx/clipper_instance.h>
#include <omx-dsp/fx/comp_instance.h>
#include <omx-dsp/fx/debleed_instance.h>
#include <omx-dsp/fx/deesser_instance.h>
#include <omx-dsp/fx/delay_instance.h>
#include <omx-dsp/fx/doubler_instance.h>
#include <omx-dsp/fx/drive_instance.h>
#include <omx-dsp/fx/dyneq_instance.h>
#include <omx-dsp/fx/eq_instance.h>
#include <omx-dsp/fx/flanger_instance.h>
#include <omx-dsp/fx/gate_instance.h>
#include <omx-dsp/fx/geq_instance.h>
#include <omx-dsp/fx/leveler_instance.h>
#include <omx-dsp/fx/limiter_instance.h>
#include <omx-dsp/fx/mbcomp_instance.h>
#include <omx-dsp/fx/phaser_instance.h>
#include <omx-dsp/fx/pitch_instance.h>
#include <omx-dsp/fx/plosive_instance.h>
#include <omx-dsp/fx/reverb_instance.h>
#include <omx-dsp/fx/rotary_instance.h>
#include <omx-dsp/fx/suboct_instance.h>
#include <omx-dsp/fx/tone_instance.h>
#include <omx-dsp/fx/transient_instance.h>
#include <omx-dsp/fx/tremolo_instance.h>
#include <omx-dsp/fx/trim_instance.h>
#include <omx-dsp/fx/glue_instance.h>
#include <omx-dsp/fx/loudlevel_instance.h>
#include <omx-dsp/fx/spring_instance.h>
#include <omx-dsp/fx/amp_instance.h>
#include <omx-dsp/fx/upward_instance.h>
#include <omx-dsp/fx/width_instance.h>
#include <omx-dsp/fx/face.h>
#include <omx-dsp/fx/kernels.h>


#define BLOCK_MAX 512u
#define STEPS_MAX 8

/* The ports of one resolve, read off the cursor `c`; the loop hands each instance its own copy, so
 * both see the same words. */
#define F() fuzz_f32(c)
#define I() fuzz_int(c)

struct fx {
  const char *name;
  size_t size;
  int (*init)(void *, float);
  void (*resolve)(void *, int bypass, struct fuzz_in *c);
  void (*run)(void *, const float *il, const float *ir, float *ol, float *or_, uint32_t n);
};

/* One effect: its type, init, the resolve body (reading ports with F() and I() from `c`) and the
 * run call. `bypass` is the first port of every face. */
#define FX_RUN_STD(prefix, T) \
  static void prefix##_run(void *s, const float *il, const float *ir, float *ol, float *or_, uint32_t n) { \
    omx_##prefix##_instance_run((T *)s, il, ir, ol, or_, n); \
  }
#define FX_INIT_STD(prefix, T) \
  static int prefix##_init(void *s, float sr) { return omx_##prefix##_instance_init((T *)s, sr); }
#define FX_STD(prefix, T, ...) \
  FX_INIT_STD(prefix, T) \
  FX_RUN_STD(prefix, T) \
  static void prefix##_resolve(void *s_, int bypass, struct fuzz_in *c) { \
    T *s = (T *)s_; \
    (void)c; \
    __VA_ARGS__ \
  }

FX_STD(chorus, OmxChorusInstance,
       { float spread = F(), rate = F(), depth = F(), voices = F(), mix = F();
         omx_chorus_instance_resolve(s, bypass, spread, rate, depth, voices, mix); })
FX_STD(clipper, OmxClipperInstance,
       { float dr = F(), ce = F(), so = F(); omx_clipper_instance_resolve(s, bypass, dr, ce, so); })
FX_STD(deesser, OmxDeesserInstance,
       { float f = F(), w = F(), th = F(), ra = F(), rg = F(), at = F(), re = F();
         int mode = I();
         omx_deesser_instance_resolve(s, bypass, f, w, th, ra, rg, at, re, mode); })
FX_STD(delay, OmxDelayInstance,
       { float t = F(), fb = F(), tone = F(), mix = F();
         int pp = I(), sync = I(), div = I(), mode = I();
         float dd = F(), dt = F(), dr = F();
         float nt = F(), g0 = F(), p0 = F(), g1 = F(), p1 = F(), g2 = F(), p2 = F(), g3 = F(), p3 = F();
         int f1 = I(), f2 = I(), f3 = I();
         omx_delay_instance_set_tempo(s, F());
         omx_delay_instance_resolve(s, bypass, t, fb, tone, mix, pp, nt, g0, p0, f1, g1, p1, f2, g2, p2, f3, g3, p3, sync, div, mode, dd, dt, dr); })
FX_STD(doubler, OmxDoublerInstance,
       { float v = F(), d = F(), dc = F(), mr = F(), md = F(), sp = F(), mx = F();
         omx_doubler_instance_resolve(s, bypass, v, d, dc, mr, md, sp, mx); })
FX_STD(drive, OmxDriveInstance,
       { float am = F(), ch = F(), bf = F(), mx = F(), tr = F();
         int cu = I(), ba = I(), ag = I(), sl = I(), hf = I(), os = I();
         omx_drive_instance_resolve(s, bypass, am, ch, bf, mx, tr, cu, ba, ag, sl, hf, os); })
FX_STD(flanger, OmxFlangerInstance,
       { float r = F(), d = F(), fb = F(), m = F(); omx_flanger_instance_resolve(s, bypass, r, d, fb, m); })
FX_STD(leveler, OmxLevelerInstance,
       { float a = F(); int d = I(), sp = I(); omx_leveler_instance_resolve(s, bypass, a, d, sp); })
FX_STD(limiter, OmxLimiterInstance,
       { float ce = F(), la = F(), re = F(); omx_limiter_instance_resolve(s, bypass, ce, la, re); })
FX_STD(phaser, OmxPhaserInstance,
       { float r = F(), b = F(), d = F(), st = F(), fb = F(), m = F();
         omx_phaser_instance_resolve(s, bypass, r, b, d, st, fb, m); })
FX_STD(pitch, OmxPitchInstance,
       { float se = F(), ce = F(), m = F(); omx_pitch_instance_resolve(s, bypass, se, ce, m); })
FX_STD(plosive, OmxPlosiveInstance,
       { float a = F(), b = F(), cc = F(), d = F(), e = F(), f = F(), g = F(), h = F(), i = F();
         omx_plosive_instance_resolve(s, bypass, a, b, cc, d, e, f, g, h, i); })
FX_STD(reverb, OmxReverbInstance,
       { float pm = F(), mix = F(), size = F(), damp = F(), width = F(), pre = F(), lc = F(), hc = F();
         float rev = F(), hold = F(), rel = F(), gt = F();
         int alg = I();
         float ed = F(), td = F(), es = F(), dd = F(), dth = F(), dr = F();
         int wd = I();
         float df = F(), dt = F();
         omx_reverb_instance_resolve(s, bypass, pm, mix, size, damp, width, pre, lc, hc, rev, hold, rel, gt, alg,
                                     ed, td, es, dd, dth, dr, wd, df, dt); })
FX_STD(rotary, OmxRotaryInstance,
       { float a = F(), b = F(), cc = F(), d = F(), e = F(), f = F(), g = F(); int sp = I();
         omx_rotary_instance_resolve(s, bypass, a, b, cc, d, e, f, g, sp); })
FX_STD(suboct, OmxSuboctInstance,
       { int r = I(); float o1 = F(), o2 = F(), dry = F(), tg = F();
         omx_suboct_instance_resolve(s, bypass, r, o1, o2, dry, tg); })
FX_STD(tone, OmxToneInstance,
       { float a = F(), b = F(), cc = F(), d = F(); omx_tone_instance_resolve(s, bypass, a, b, cc, d); })
FX_STD(transient, OmxTransientInstance,
       { float a = F(), b = F(), cc = F(), d = F(), e = F(); omx_transient_instance_resolve(s, bypass, a, b, cc, d, e); })
FX_STD(tremolo, OmxTremoloInstance,
       { float r = F(), d = F(), m = F(); int mode = I(); omx_tremolo_instance_resolve(s, bypass, r, d, m, mode); })
FX_STD(trim, OmxTrimInstance, { omx_trim_instance_resolve(s, bypass, F()); })
FX_STD(glue, OmxGlueInstance,
       { float t = F(); int r = I(), a = I(), l = I(); float m = F(), h = F(), x = F(); int tp = I();
         omx_glue_instance_resolve(s, bypass, t, r, a, l, m, h, x, tp); })
FX_STD(loudlevel, OmxLoudlevelInstance,
       { float t = F(), r = F(), v = F(), g = F(); int w = I(); omx_loudlevel_instance_resolve(s, bypass, t, r, v, g, w); })
FX_STD(spring, OmxSpringInstance,
       { float d = F(), l = F(), t = F(), p = F(), m = F(); omx_spring_instance_resolve(s, bypass, d, l, t, p, m); })
FX_STD(amp, OmxAmpInstance,
       { float g = F(), b = F(), m = F(), t = F(), p = F(), sg = F(), ms = F(); int cb = I(); float mc = F(), o = F();
         omx_amp_instance_resolve(s, bypass, g, b, m, t, p, sg, ms, cb, mc, o); })
FX_STD(balancer, OmxBalancerInstance,
       { float a = F(), r = F(), v = F(), l = F(); omx_balancer_instance_resolve(s, bypass, a, r, v, l); })
FX_STD(upward, OmxUpwardInstance,
       { float t = F(), r = F(), g = F(), a = F(), l = F(); omx_upward_instance_resolve(s, bypass, t, r, g, a, l); })
FX_STD(width, OmxWidthInstance,
       { float w = F(); int ps = I(); float pm = F(); int bm = I(); float bh = F();
         omx_width_instance_resolve(s, bypass, w, ps, pm, bm, bh); })
/* A kernel the generic face serves (fx/face.h): the face and the kernel's state as one row, its ports the
 * descriptor's controls in their declared order, one raw float word each, the face resolving them. */
#define FX_FACE(k) \
  struct face_##k { struct omx_fx_face f; struct omx_##k##_kernel st; }; \
  static int k##_init(void *s, float sr) { \
    struct face_##k *u = s; \
    return omx_fx_face_init(&u->f, omx_fx_kernel(#k), &u->st, sr); \
  } \
  static void k##_resolve(void *s, int bypass, struct fuzz_in *c) { \
    struct face_##k *u = s; \
    float v[OMX_KERNEL_PARAMS_MAX]; \
    for (uint32_t i = 0; i < omx_fx_kernel(#k)->n_params; i++) v[i] = F(); \
    omx_fx_face_resolve(&u->f, bypass, v); \
  } \
  static void k##_run(void *s, const float *il, const float *ir, float *ol, float *or_, uint32_t n) { \
    omx_fx_face_run(&((struct face_##k *)s)->f, il, ir, ol, or_, n); \
  }
FX_FACE(align)
FX_FACE(idelay)

/* The faces with array ports, and the two with a key or a double rate. */
FX_INIT_STD(comp, OmxCompInstance)
FX_RUN_STD(comp, OmxCompInstance)
static void comp_resolve(void *s_, int bypass, struct fuzz_in *c) {
  OmxCompInstance *s = (OmxCompInstance *)s_;
  float th = F(), ra = F(), kn = F(), at = F(), re = F(), mk = F(), mx = F();
  int kind = I(), dov = I(), dtop = I(), ks = I();
  float khp = F(), klp = F(), kt = F();
  int kl = I();
  float ho = F();
  int dl = I(), du = I();
  float rg = F();
  int rm = I();
  omx_comp_instance_resolve(s, bypass, th, ra, kn, at, re, mk, mx, kind, dov, dtop, ks, khp, klp, kt, kl, ho, dl, du,
                            rg, rm);
}

FX_INIT_STD(gate, OmxGateInstance)
static void gate_run(void *s, const float *il, const float *ir, float *ol, float *or_, uint32_t n) {
  omx_gate_instance_run((OmxGateInstance *)s, il, il, ir, ol, or_, n);
}
static void gate_resolve(void *s_, int bypass, struct fuzz_in *c) {
  OmxGateInstance *s = (OmxGateInstance *)s_;
  int ks = I();
  float th = F(), rg = F(), k0 = F(), k1 = F(), at = F(), ho = F(), re = F(), hy = F(), ra = F(), hp = F(),
        lp = F();
  int kl = I();
  float kt = F();
  omx_gate_instance_resolve(s, bypass, ks, th, rg, k0, k1, at, ho, re, hy, ra, hp, lp, kl, kt);
}

FX_RUN_STD(dyneq, OmxDyneqInstance)
FX_INIT_STD(dyneq, OmxDyneqInstance)
static void dyneq_resolve(void *s_, int bypass, struct fuzz_in *c) {
  OmxDyneqInstance *s = (OmxDyneqInstance *)s_;
  enum { N = OMX_DYNEQ_INSTANCE_BANDS };
  int on[N], ty[N], dm[N], li[N];
  float fr[N], ga[N], q[N], th[N], ra[N], rg[N], at[N], re[N];
  for (int i = 0; i < N; i++) {
    on[i] = I(); ty[i] = I(); dm[i] = I(); li[i] = I();
    fr[i] = F(); ga[i] = F(); q[i] = F(); th[i] = F(); ra[i] = F(); rg[i] = F(); at[i] = F(); re[i] = F();
  }
  omx_dyneq_instance_resolve(s, bypass, on, ty, fr, ga, q, dm, th, ra, rg, at, re, li, F());
}

FX_RUN_STD(eq, OmxEqInstance)
FX_INIT_STD(eq, OmxEqInstance)
static void eq_resolve(void *s_, int bypass, struct fuzz_in *c) {
  OmxEqInstance *s = (OmxEqInstance *)s_;
  enum { N = OMX_EQ_INSTANCE_BANDS };
  int hon = I(), hsl = I(), lon = I(), lsl = I();
  float hf = F(), lf = F();
  int ty[N], on[N];
  float fr[N], ga[N], q[N];
  for (int i = 0; i < N; i++) { ty[i] = I(); on[i] = I(); fr[i] = F(); ga[i] = F(); q[i] = F(); }
  omx_eq_instance_resolve(s, bypass, hon, hf, hsl, lon, lf, lsl, ty, fr, ga, q, on);
}

FX_RUN_STD(geq, OmxGeqInstance)
static int geq_init(void *s, float sr) { return omx_geq_instance_init((OmxGeqInstance *)s, (double)sr); }
static void geq_resolve(void *s_, int bypass, struct fuzz_in *c) {
  float band[OMX_GEQ_BANDS];
  for (int i = 0; i < OMX_GEQ_BANDS; i++) band[i] = F();
  omx_geq_instance_resolve((OmxGeqInstance *)s_, bypass, band);
}

FX_RUN_STD(mbcomp, OmxMbcompInstance)
FX_INIT_STD(mbcomp, OmxMbcompInstance)
static void mbcomp_resolve(void *s_, int bypass, struct fuzz_in *c) {
  OmxMbcompInstance *s = (OmxMbcompInstance *)s_;
  float bands = F(), xo[OMX_MBC_MAX_XOVERS];
  float th[OMX_MBC_MAX_BANDS], ra[OMX_MBC_MAX_BANDS], at[OMX_MBC_MAX_BANDS], re[OMX_MBC_MAX_BANDS],
      mk[OMX_MBC_MAX_BANDS];
  int so[OMX_MBC_MAX_BANDS], bb[OMX_MBC_MAX_BANDS];
  for (int i = 0; i < OMX_MBC_MAX_XOVERS; i++) xo[i] = F();
  for (int i = 0; i < OMX_MBC_MAX_BANDS; i++) {
    th[i] = F(); ra[i] = F(); at[i] = F(); re[i] = F(); mk[i] = F(); so[i] = I(); bb[i] = I();
  }
  float mix = F(), out = F();
  omx_mbcomp_instance_resolve(s, bypass, bands, xo, th, ra, at, re, mk, so, bb, mix, out);
}

/* the bleed suppressor is mono with references: the left leg is the target, the right its one reference, and the
 * right leg comes out as it went in */
FX_INIT_STD(debleed, OmxDebleedInstance)
static void debleed_run(void *s, const float *il, const float *ir, float *ol, float *or_, uint32_t n) {
  const float *refs[1] = {ir};
  if (or_ != ir) memmove(or_, ir, n * sizeof(float));
  omx_debleed_instance_run((OmxDebleedInstance *)s, il, refs, 1u, ol, n);
}
static void debleed_resolve(void *s_, int bypass, struct fuzz_in *c) {
  float dp = F(), ov = F(), op = F(), rt = F(), mu = F(), fz = F();
  int bk = I(), ln = I(), rs = I();
  float mx = F();
  int cn = I();
  omx_debleed_instance_resolve((OmxDebleedInstance *)s_, bypass, dp, ov, op, rt, mu, fz, bk, ln, rs, mx, cn);
}

#define ROW(prefix, T) {#prefix, sizeof(T), prefix##_init, prefix##_resolve, prefix##_run}
static const struct fx FX[] = {
    ROW(chorus, OmxChorusInstance),   ROW(comp, OmxCompInstance),       ROW(deesser, OmxDeesserInstance),
    ROW(delay, OmxDelayInstance),     ROW(doubler, OmxDoublerInstance), ROW(drive, OmxDriveInstance),
    ROW(dyneq, OmxDyneqInstance),     ROW(eq, OmxEqInstance),           ROW(flanger, OmxFlangerInstance),
    ROW(gate, OmxGateInstance),       ROW(geq, OmxGeqInstance),         ROW(leveler, OmxLevelerInstance),
    ROW(limiter, OmxLimiterInstance), ROW(mbcomp, OmxMbcompInstance),   ROW(phaser, OmxPhaserInstance),
    ROW(pitch, OmxPitchInstance),     ROW(plosive, OmxPlosiveInstance), ROW(reverb, OmxReverbInstance),
    ROW(rotary, OmxRotaryInstance),   ROW(suboct, OmxSuboctInstance),   ROW(tone, OmxToneInstance),
    ROW(transient, OmxTransientInstance), ROW(tremolo, OmxTremoloInstance), ROW(trim, OmxTrimInstance),
    ROW(width, OmxWidthInstance),     ROW(clipper, OmxClipperInstance),
    ROW(upward, OmxUpwardInstance),   ROW(glue, OmxGlueInstance),
    ROW(loudlevel, OmxLoudlevelInstance), ROW(spring, OmxSpringInstance),
    ROW(balancer, OmxBalancerInstance),
    /* appended, so every older seed's first byte still picks its face: the generic face's kernels */
    ROW(align, struct face_align),    ROW(idelay, struct face_idelay),
    /* appended: the guitar amp */
    ROW(amp, OmxAmpInstance),
    ROW(debleed, OmxDebleedInstance),
};
#define FX_COUNT (sizeof FX / sizeof FX[0])

/* Whether a face's init owes the rate a yes, by the harness's own reading of each face's init:
 * the nine rates of the oracle grid for a face that binds to them (omx_instance_bind), any rate
 * above 0 for the dynamics faces and the trim, and above twice the highest frequency it must
 * place for the three faces that say so: the tremolo's fastest rate, the phaser's top corner and
 * the graphic EQ's highest ISO centre, 20 kHz. Never omx_rate_is_oracle_full() or the faces' own
 * tests. */
static int rate_owed(const char *name, float sr) {
  static const float grid[OMX_ORACLE_FULL_RATES_COUNT] = OMX_ORACLE_FULL_RATES_INIT;
  if (!(sr > 0.0f) || sr - sr != 0.0f) return 0;
  if (!strcmp(name, "comp") || !strcmp(name, "gate") || !strcmp(name, "trim")) return 1;
  if (!strcmp(name, "tremolo")) return sr > 2.0f * (float)OMX_TREMOLO_RATE_RANGE_MAX;
  if (!strcmp(name, "phaser")) return sr > 2.0f * (float)OMX_PHASER_F_TOP_HZ;
  if (!strcmp(name, "geq")) return sr > 2.0f * 20000.0f;
  for (uint32_t i = 0; i < OMX_ORACLE_FULL_RATES_COUNT; i++)
    if (grid[i] == sr) return 1;
  return 0;
}

/* The frames a face may take to change over into its bypass, by the harness's own reading of each face: debleed
 * cross-fades over one of its blocks, every other face is bypassed from the first frame. */
static uint32_t changeover_owed(const char *name) {
  return !strcmp(name, "debleed") ? OMX_DEBLEED_INSTANCE_BLOCK_MAX : 0u;
}

static void *fx_alloc(size_t size) {
  size = (size + 63u) & ~(size_t)63u;
  void *p = aligned_alloc(64, size);
  /* not a property: malloc failed */
  if (!p) abort();
  memset(p, 0xA5, size); /* the face's init must set every byte it reads */
  return p;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  struct fuzz_in in = fuzz_in(data, size);
  const struct fx *fx = &FX[fuzz_u8(&in) % FX_COUNT];
  const uint8_t flags = fuzz_u8(&in);
  const unsigned bmode = (unsigned)(flags >> 1);
  const int hostile = (int)(bmode & 1u);
  const float rate = (flags & 1u) ? fuzz_range(&in, 8000.0f, 768000.0f) : fuzz_rate(&in);

  fuzz_rate_undeclared = !omx_rate_is_declared(rate);
  char ctx[64];
  snprintf(ctx, sizeof ctx, "%s at %g Hz", fx->name, (double)rate);
  fuzz_ledger_reset();
  void *a = fx_alloc(fx->size), *b = fx_alloc(fx->size), *t = hostile ? fx_alloc(fx->size) : NULL;
  const int ra = fx->init(a, rate), rb = fx->init(b, rate);
  if (t) (void)fx->init(t, rate);
  /* Two inits at one rate answer the same.
   * mutant: include/omx-dsp/fx/trim_instance.h:83 `return 1;` -> `{ static int calls; return calls++ % 2; }`
   * input: trim-neutral */
  if (!(ra == rb)) {
    FUZZ_SAY("%s: two inits at %g disagree (%d, %d)", fx->name, (double)rate, ra, rb);
    abort();
  }
  /* An init takes exactly the rates its face owes a yes: a face bound to the grid refuses every
   * rate off it, and a face that takes any rate above its floor refuses none of them.
   * mutant: include/omx-dsp/fx/instance_io.h:157 `return omx_rate_is_oracle_full(sr);` -> `return sr > 0.0f;`
   * input: refused-rate
   * mutant: include/omx-dsp/fx/instance_io.h:173 `return sr > 0.0f;` -> `return omx_rate_is_oracle_full(sr);`
   * input: comp-22050 */
  if (!(ra == rate_owed(fx->name, rate))) {
    FUZZ_SAY("%s: init at %g answered %d, the face owes %d", fx->name, (double)rate, ra, rate_owed(fx->name, rate));
    abort();
  }
  fuzz_ledger_check(ctx, omx_rate_is_declared(rate));
  const int ready = ra;
  uint32_t bypassed = 0; /* the bypassed frames since the effect was last on */
  const int one_output = !strcmp(fx->name, "debleed"); /* its right leg is the reference, handed on by debleed_run() */

  for (int step = 0; step < STEPS_MAX && in.n > 0; step++) {
    const int bypass = (int)fuzz_u8(&in) & 1;
    /* the ports: the words the resolve reads are the next bytes of the input; it works on a copy
     * of the cursor so both instances take the same ones, and the real cursor then skips them. */
    struct fuzz_in pa = in, pb = in, pt = in;
    fx->resolve(a, bypass, &pa);
    fx->resolve(b, bypass, &pb);
    if (t) fx->resolve(t, bypass, &pt);
    in = pa;
    fuzz_ledger_check(ctx, omx_rate_is_declared(rate));

    const uint32_t n = 1u + fuzz_u16(&in) % BLOCK_MAX;
    float il[BLOCK_MAX], ir[BLOCK_MAX], ol[BLOCK_MAX], orr[BLOCK_MAX], al[BLOCK_MAX], ar[BLOCK_MAX];
    fuzz_block(&in, il, n, bmode);
    fuzz_block(&in, ir, n, bmode);
    memcpy(al, il, n * sizeof(float));
    memcpy(ar, ir, n * sizeof(float));
    fx->run(a, al, ar, al, ar, n);
    fx->run(b, il, ir, ol, orr, n);
    float tl[BLOCK_MAX], tr[BLOCK_MAX]; /* T's block */
    for (uint32_t i = 0; t && i < n; i++) {
      const int as_it_is = bypass || !ready;
      tl[i] = as_it_is || fabsf(il[i]) <= OMX_SAMPLE_MAX ? il[i] : 0.0f;
      tr[i] = as_it_is || fabsf(ir[i]) <= OMX_SAMPLE_MAX ? ir[i] : 0.0f;
    }
    if (t) fx->run(t, tl, tr, tl, tr, n);

    /* Aliasing is safe: running in place gives the samples of running out of place, bit for bit.
     * mutant: include/omx-dsp/fx/trim_instance.h:125 `!s->bypass)) return;` -> `!s->bypass)) return; if (out_l == in_l) out_l[0] += 1.0f;`
     * input: trim-neutral */
    if (!(memcmp(al, ol, n * sizeof(float)) == 0 && memcmp(ar, orr, n * sizeof(float)) == 0)) {
      FUZZ_SAY("%s: running in place gives other samples than running out of place", fx->name);
      abort();
    }
    if (!ready) {
      /* A refused init leaves run() the identity, bit for bit, whatever the ports say.
       * mutant: include/omx-dsp/fx/instance_io.h:201 `!(s)->ready) return;` -> `!(s)->ready) { (out_l)[0] = 0.5f; return; }`
       * input: refused-rate */
      if (!(memcmp(il, ol, n * sizeof(float)) == 0 && memcmp(ir, orr, n * sizeof(float)) == 0)) {
        FUZZ_SAY("%s: a refused init leaves run() other than the identity", fx->name);
        abort();
      }
    } else {
      /* An instance gives finite samples back at any port value, unless it is bypassed and took others.
       * mutant: include/omx-dsp/fx/trim_instance.h:127 `out_l[i] *= omx_ramp_at(g, i)` -> `out_l[i] = NAN`
       * input: trim-neutral */
      if (!(fuzz_all_finite(ol, n) && (one_output || fuzz_all_finite(orr, n))) && !(bypass && hostile)) {
        FUZZ_SAY("%s: a non-finite sample out", fx->name);
        abort();
      }
      /* While the effect is on a word that no sound can be counts as 0: with 0 in its place it sounds the same, bit for bit.
       * mutant: include/omx-dsp/sample.h:38 `fabsf(x) <= OMX_SAMPLE_MAX ? x : 0.0f` -> `fabsf(x) <= OMX_SAMPLE_MAX ? x : 1.0f`
       * input: trim-bad-sample */
      if (t && !(memcmp(al, tl, n * sizeof(float)) == 0 && (one_output || memcmp(ar, tr, n * sizeof(float)) == 0))) {
        FUZZ_SAY("%s: a word that no sound can be is not taken as 0", fx->name);
        abort();
      }
      /* Bypassed and past its change-over, an instance hands its block on bit for bit, whatever is in it.
       * mutant: include/omx-dsp/fx/instance_io.h:115 `n) || !engaged) return 0;` -> `n)) return 0;`
       * input: trim-bad-sample */
      if (bypass && bypassed >= changeover_owed(fx->name) && !(memcmp(il, ol, n * sizeof(float)) == 0 && memcmp(ir, orr, n * sizeof(float)) == 0)) {
        FUZZ_SAY("%s: a bypassed instance changes its block", fx->name);
        abort();
      }
    }
    bypassed = bypass ? bypassed + n : 0u;
    fuzz_ledger_check(ctx, omx_rate_is_declared(rate));
  }
  free(a);
  free(b);
  free(t);
  return 0;
}
