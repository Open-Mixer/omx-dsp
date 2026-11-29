// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/*
 * meter_view_door.test <libomxdsp-view.so.0> <meter-view.json> — the meter view door (docs/meter-view-door.md) is the
 * view law. The object is loaded by its path with dlopen() and each symbol found with dlsym(), as a ctypes caller
 * does; the state is a zeroed block of the size the door names. Every marker of the file's held and fall cases and
 * every clip word of its clip case must come back through the door: the held and fall markers within 1e-12, the clip
 * word exactly. The file's law must be the declared numbers. Exit 0 green, 1 a check failed, 2 the object or the file
 * cannot be had.
 */
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <omxdsp/mix/omx_meter_view.h>

typedef size_t (*size_fn)(void);
typedef double (*step_fn)(void *, double, double, double, double);
typedef bool (*clip_fn)(void *, bool);
typedef void (*clear_fn)(void *);

static int failed;

static void ok(int cond, const char *what, double got, double want) {
  printf("%s [view_door] %s (got %.17g, want %.17g)\n", cond ? "ok  " : "FAIL", what, got, want);
  if (!cond) failed++;
}

static double num(const char *line, const char *key) {
  char pat[64];
  snprintf(pat, sizeof pat, "\"%s\": ", key);
  const char *p = strstr(line, pat);
  return p ? strtod(p + strlen(pat), NULL) : NAN;
}

static int arr(const char *line, const char *key, double *out, int max) {
  char pat[64];
  snprintf(pat, sizeof pat, "\"%s\": [", key);
  const char *p = strstr(line, pat);
  if (!p) return -1;
  p += strlen(pat);
  int n = 0;
  while (*p && *p != ']') {
    char *end;
    const double x = strtod(p, &end);
    if (end == p || n >= max) return -1;
    out[n++] = x;
    p = end;
    while (*p == ',' || *p == ' ') p++;
  }
  return *p == ']' ? n : -1;
}

#define MAX_TICKS 512

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: meter_view_door.test <libomxdsp-view.so.0> <meter-view.json>\n");
    return 2;
  }
  void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!h) {
    fprintf(stderr, "meter_view_door: %s cannot be loaded: %s\n", argv[1], dlerror());
    return 2;
  }
  size_fn size = (size_fn)dlsym(h, "omxdsp_meter_view_size");
  step_fn step = (step_fn)dlsym(h, "omxdsp_meter_view_step");
  clip_fn clip = (clip_fn)dlsym(h, "omxdsp_meter_view_clip");
  clear_fn clear = (clear_fn)dlsym(h, "omxdsp_meter_view_clip_clear");
  ok(size && step && clip && clear, "the door exports size, step, clip and clip_clear", !!size + !!step + !!clip + !!clear, 4);
  if (!(size && step && clip && clear)) return 1;
  ok(size() == sizeof(struct omx_meter_view), "the door's state is struct omx_meter_view", (double)size(),
     (double)sizeof(struct omx_meter_view));

  FILE *f = fopen(argv[2], "r");
  if (!f) {
    fprintf(stderr, "meter_view_door: %s cannot be read\n", argv[2]);
    return 2;
  }
  static char line[1 << 16];
  static double fill[MAX_TICKS], dt[MAX_TICKS], want[MAX_TICKS], clipin[MAX_TICKS], clr[MAX_TICKS];
  const size_t bytes = size() > sizeof(struct omx_meter_view) ? size() : sizeof(struct omx_meter_view);
  int held = 0, fall = 0, clips = 0, law = 0;
  double worst = 0.0;
  while (fgets(line, sizeof line, f)) {
    if (strstr(line, "\"law\": {")) {
      ok(num(line, "floorDb") == OMX_METER_VIEW_FLOOR_DB && num(line, "fallDbPerSecond") == OMX_METER_VIEW_FALL_DB_PER_SECOND,
         "the file's law is the declared floor and fall", num(line, "fallDbPerSecond"), OMX_METER_VIEW_FALL_DB_PER_SECOND);
      law++;
      continue;
    }
    void *v = calloc(1, bytes);
    if (!v) return 2;
    if (strstr(line, "\"set\": \"held\"")) {
      const int n = arr(line, "fill", fill, MAX_TICKS), m = arr(line, "dt", dt, MAX_TICKS),
                k = arr(line, "marker", want, MAX_TICKS);
      int bad = !(n > 0 && n == m && n == k);
      for (int i = 0; !bad && i < n; i++) {
        const double d = fabs(step(v, fill[i], dt[i], OMX_METER_VIEW_FALL_DB_PER_SECOND, OMX_METER_VIEW_FLOOR_DB) - want[i]);
        if (!(d <= 1e-12)) bad++;
        if (d > worst || d != d) worst = d;
      }
      if (bad) ok(0, "held: a marker through the door is not the file's", worst, 1e-12);
      held++;
    } else if (strstr(line, "\"set\": \"fall\"")) {
      const double hz = num(line, "drawHz"), live = num(line, "live");
      const int n = arr(line, "marker", want, MAX_TICKS);
      int bad = !(n > 1 && hz > 0.0);
      double d = fabs(step(v, 1.0, 0.0, OMX_METER_VIEW_FALL_DB_PER_SECOND, OMX_METER_VIEW_FLOOR_DB) - want[0]);
      if (!(d <= 1e-12)) bad++;
      for (int i = 1; !bad && i < n; i++) {
        d = fabs(step(v, live, 1.0 / hz, OMX_METER_VIEW_FALL_DB_PER_SECOND, OMX_METER_VIEW_FLOOR_DB) - want[i]);
        if (!(d <= 1e-12)) bad++;
        if (d > worst || d != d) worst = d;
      }
      if (bad) ok(0, "fall: a marker through the door is not the file's", worst, 1e-12);
      fall++;
    } else if (strstr(line, "\"set\": \"clip\"")) {
      const int n = arr(line, "clip", clipin, MAX_TICKS), m = arr(line, "clear", clr, MAX_TICKS),
                k = arr(line, "lit", want, MAX_TICKS);
      int bad = !(n > 0 && n == m && n == k);
      for (int i = 0; !bad && i < n; i++) {
        if (clr[i] != 0.0) clear(v);
        if ((clip(v, clipin[i] != 0.0) ? 1.0 : 0.0) != want[i]) bad++;
      }
      ok(!bad, "clip: the word at every tick through the door is the file's", bad, 0);
      clips++;
    }
    free(v);
  }
  fclose(f);
  ok(law == 1 && held >= 1 && fall >= 1 && clips == 1, "the file's law, held, fall and clip cases were all read", held + fall + clips,
     0);
  ok(worst <= 1e-12, "every held and fall marker through the door is the file's within 1e-12", worst, 1e-12);
  printf("meter_view_door: %d held, %d fall, %d clip cases through %s; worst marker %.3g; %d failed\n", held, fall, clips,
         argv[1], worst, failed);
  dlclose(h);
  return failed ? 1 : 0;
}
