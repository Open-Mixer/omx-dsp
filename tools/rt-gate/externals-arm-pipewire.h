// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/*
 * externals-arm-pipewire.h — the PipeWire cases of externals-arm.c (class host-buffer): the five calls a PipeWire
 * process callback makes to reach its block. Included by that file alone.
 *
 * They are measured where PipeWire documents them, in the process callback: the arm starts a private daemon (its own
 * runtime directory, configuration and name, a dummy driver at 48 kHz over 256 frames; no session manager, no device)
 * and connects six nodes to it, a filter pair on an audio port, a filter pair on a MIDI port and a stream pair, each
 * pair linked, so every call is made on both directions and returns a real buffer. A call that returned no buffer is
 * not counted: it took the early way out. The window opens around the one call, on the process thread only.
 *
 * Two things are counted in the window: allocations (the interposed allocator) and system calls
 * (externals-arm-syscalls.h). Where the kernel cannot count them the line says `syscalls=uncounted`.
 *
 * Built without PipeWire, or with no daemon to start: SKIPPED by name. PipeWire present but not serving: FAILED.
 */
#ifndef OMX_RT_GATE_EXTERNALS_ARM_PIPEWIRE_H
#define OMX_RT_GATE_EXTERNALS_ARM_PIPEWIRE_H

enum { PW_GET_DSP, PW_FILTER_DEQUEUE, PW_FILTER_QUEUE, PW_STREAM_DEQUEUE, PW_STREAM_QUEUE, PW_CASES };
static const char *const PW_CASE[PW_CASES] = {"pw_filter_get_dsp_buffer", "pw_filter_dequeue_buffer",
                                              "pw_filter_queue_buffer", "pw_stream_dequeue_buffer",
                                              "pw_stream_queue_buffer"};
enum { PW_PLAIN, PW_ALLOCATES, PW_ENTERS_KERNEL }; /* the two sabotages: what is planted beside each call */

#ifdef OMX_RT_GATE_ARM_PIPEWIRE
#include <errno.h>
#include <pipewire/filter.h>
#include <pipewire/pipewire.h>
#include <signal.h>
#include <spa/control/control.h>
#include <spa/param/buffers.h>
#include <spa/param/format-utils.h>
#include <spa/pod/builder.h>
#include <spawn.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
#define PW_WANT 400 /* the calls each direction of each case must make inside the window */

struct pw_tally { _Atomic long calls, allocations, syscalls; };
static struct pw_tally pw_tally[PW_CASES][2]; /* [case][0 output, 1 input] */
static _Atomic int pw_window, pw_dispatch, pw_off_thread;
static int pw_plant;
static struct pw_data_loop *pw_loop_of_arm;

static _Thread_local int pw_ready;

/* The window of one call: opened and closed around it, on this thread. */
static long pw_open(void) {
  sys_entered = 0;
  armed_here = 1;
  long before = allocations;
  if (pw_ready > 0) SYS_SHUT();
  if (pw_plant == PW_ALLOCATES) free(strdup("x"));
  if (pw_plant == PW_ENTERS_KERNEL) syscall(SYS_getppid);
  return before;
}
static void pw_close(int which, int input, long before, int reached) {
  SYS_LET();
  armed_here = 0;
  if (!reached || !pw_window) return;
  struct pw_tally *t = &pw_tally[which][input];
  atomic_fetch_add(&t->calls, 1);
  atomic_fetch_add(&t->allocations, allocations - before);
  atomic_fetch_add(&t->syscalls, sys_entered);
}

/* The first cycle of the process thread: the dispatch armed, and the thread is the client's data loop. */
static void pw_enter(void) {
  if (pw_ready) return;
  pw_ready = sys_count_here() ? 1 : -1;
  if (pw_ready > 0) atomic_store(&pw_dispatch, 1);
  if (!pw_data_loop_in_thread(pw_loop_of_arm)) atomic_store(&pw_off_thread, 1);
}

struct pw_end {
  struct pw_filter *filter;
  struct pw_stream *stream;
  void *port;
  int input;
};

/* An empty sequence: a MIDI block with nothing in it, a valid block for whoever reads it. */
static void pw_fill(struct pw_buffer *buf) {
  struct spa_data *d = &buf->buffer->datas[0];
  struct spa_pod_sequence none = {{sizeof(struct spa_pod_sequence_body), SPA_TYPE_Sequence}, {0, 0}};
  if (!d->data || d->maxsize < sizeof none) return;
  memcpy(d->data, &none, sizeof none);
  d->chunk->offset = 0;
  d->chunk->stride = 1;
  d->chunk->size = sizeof none;
}

static void pw_on_audio(void *data, struct spa_io_position *position) {
  struct pw_end *e = data;
  pw_enter();
  uint32_t frames = (uint32_t)position->clock.duration;
  long before = pw_open();
  float *block = pw_filter_get_dsp_buffer(e->port, frames);
  pw_close(PW_GET_DSP, e->input, before, block != NULL);
  if (block && !e->input) memset(block, 0, frames * sizeof *block);
}
static void pw_on_midi(void *data, struct spa_io_position *position) {
  struct pw_end *e = data;
  (void)position;
  pw_enter();
  long before = pw_open();
  struct pw_buffer *buf = pw_filter_dequeue_buffer(e->port);
  pw_close(PW_FILTER_DEQUEUE, e->input, before, buf != NULL);
  if (!buf) return;
  if (!e->input) pw_fill(buf);
  before = pw_open();
  int r = pw_filter_queue_buffer(e->port, buf);
  pw_close(PW_FILTER_QUEUE, e->input, before, r >= 0);
}
static void pw_on_stream(void *data) {
  struct pw_end *e = data;
  pw_enter();
  long before = pw_open();
  struct pw_buffer *buf = pw_stream_dequeue_buffer(e->stream);
  pw_close(PW_STREAM_DEQUEUE, e->input, before, buf != NULL);
  if (!buf) return;
  if (!e->input) pw_fill(buf);
  before = pw_open();
  int r = pw_stream_queue_buffer(e->stream, buf);
  pw_close(PW_STREAM_QUEUE, e->input, before, r >= 0);
}

static const struct pw_filter_events PW_AUDIO_EVENTS = {PW_VERSION_FILTER_EVENTS, .process = pw_on_audio};
static const struct pw_filter_events PW_MIDI_EVENTS = {PW_VERSION_FILTER_EVENTS, .process = pw_on_midi};
static const struct pw_stream_events PW_STREAM_EVENTS = {PW_VERSION_STREAM_EVENTS, .process = pw_on_stream};

static struct pw_end pw_ends[6];
static struct pw_proxy *pw_links[3];

static uint32_t pw_node_of(const struct pw_end *e) {
  return e->filter ? pw_filter_get_node_id(e->filter) : pw_stream_get_node_id(e->stream);
}

/* One end of a pair, connected. 0 when PipeWire refused it. */
static int pw_connect_filter(struct pw_core *core, struct pw_end *e, const char *name, const char *dsp,
                             const struct pw_filter_events *events) {
  struct spa_hook *hook = calloc(1, sizeof *hook);
  e->filter = pw_filter_new(core, name, pw_properties_new(PW_KEY_NODE_NAME, name, PW_KEY_NODE_ALWAYS_PROCESS, "true", NULL));
  if (!e->filter || !hook) return 0;
  pw_filter_add_listener(e->filter, hook, events, e);
  e->port = pw_filter_add_port(e->filter, e->input ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT,
                               PW_FILTER_PORT_FLAG_MAP_BUFFERS, sizeof(int),
                               pw_properties_new(PW_KEY_FORMAT_DSP, dsp, PW_KEY_PORT_NAME, "p", NULL), NULL, 0);
  return e->port && pw_filter_connect(e->filter, PW_FILTER_FLAG_RT_PROCESS, NULL, 0) >= 0;
}
static int pw_connect_stream(struct pw_core *core, struct pw_end *e, const char *name) {
  struct spa_hook *hook = calloc(1, sizeof *hook);
  uint8_t bytes[1024];
  struct spa_pod_builder pod = SPA_POD_BUILDER_INIT(bytes, sizeof bytes);
  e->stream = pw_stream_new(core, name, pw_properties_new(PW_KEY_NODE_NAME, name, PW_KEY_NODE_ALWAYS_PROCESS, "true", NULL));
  if (!e->stream || !hook) return 0;
  pw_stream_add_listener(e->stream, hook, &PW_STREAM_EVENTS, e);
  const struct spa_pod *params[1];
  params[0] = spa_pod_builder_add_object(&pod, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
                                         SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_application),
                                         SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_control));
  return pw_stream_connect(e->stream, e->input ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, PW_ID_ANY,
                           PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS, params, 1) >= 0;
}

static void pw_iterate(struct pw_main_loop *loop, int ms) {
  struct pw_loop *l = pw_main_loop_get_loop(loop);
  struct timespec t0, t;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  do {
    pw_loop_iterate(l, 10);
    clock_gettime(CLOCK_MONOTONIC, &t);
  } while ((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000 < ms);
}

/* NULL when every direction of every case made its calls in the window, else the one that did not. */
static const char *pw_short(void) {
  static char why[160];
  for (int c = 0; c < PW_CASES; c++)
    for (int d = 0; d < 2; d++) {
      long n = atomic_load(&pw_tally[c][d].calls);
      if (n >= PW_WANT) continue;
      snprintf(why, sizeof why, "%s had a buffer %ld of %d times on the %s side in 20 s", PW_CASE[c], n, PW_WANT,
               d ? "input" : "output");
      return why;
    }
  return NULL;
}

static int pw_write(const char *dir, const char *name, const char *text) {
  char path[256];
  snprintf(path, sizeof path, "%s/%s", dir, name);
  FILE *f = fopen(path, "w");
  if (!f) return 0;
  fputs(text, f);
  return fclose(f) == 0;
}

#define PW_LIBS "context.spa-libs = { support.* = support/libspa-support }\n"
static const char PW_DAEMON_CONF[] =
    "context.properties = { core.daemon = true core.name = omx-rt-gate-arm support.dbus = false\n"
    "  default.clock.rate = 48000 default.clock.quantum = 256 default.clock.min-quantum = 256\n"
    "  default.clock.max-quantum = 256 }\n" PW_LIBS
    "context.modules = [ { name = libpipewire-module-protocol-native } { name = libpipewire-module-spa-node-factory }\n"
    "  { name = libpipewire-module-client-node } { name = libpipewire-module-access }\n"
    "  { name = libpipewire-module-link-factory } ]\n"
    "context.objects = [ { factory = spa-node-factory args = { factory.name = support.node.driver\n"
    "  node.name = arm-driver priority.driver = 20000 } } ]\n";
static const char PW_CLIENT_CONF[] =
    "context.properties = { support.dbus = false }\n" PW_LIBS
    "context.modules = [ { name = libpipewire-module-protocol-native } { name = libpipewire-module-client-node } ]\n";

/* The client's half, on a daemon that answers: the six nodes, the three links, the window. NULL when the tallies are
 * whole, else why not. */
static const char *pw_serve(struct pw_main_loop *loop, struct pw_context *context, struct pw_core *core) {
  static const char *const NAMES[6] = {"arm-audio-out", "arm-audio-in", "arm-midi-out", "arm-midi-in", "arm-stream-out", "arm-stream-in"};
  pw_loop_of_arm = pw_context_get_data_loop(context);
  for (int i = 0; i < 6; i++) {
    struct pw_end *e = &pw_ends[i];
    e->input = i % 2;
    int ok = i < 2   ? pw_connect_filter(core, e, NAMES[i], "32 bit float mono audio", &PW_AUDIO_EVENTS)
             : i < 4 ? pw_connect_filter(core, e, NAMES[i], "8 bit raw midi", &PW_MIDI_EVENTS)
                     : pw_connect_stream(core, e, NAMES[i]);
    if (!ok) return "the private daemon refused a node";
  }
  for (int i = 0; i < 6; i++) {
    for (int t = 0; t < 100 && pw_node_of(&pw_ends[i]) == PW_ID_ANY; t++) pw_iterate(loop, 100);
    if (pw_node_of(&pw_ends[i]) == PW_ID_ANY) return "a node had no id in 10 s";
  }
  pw_iterate(loop, 300);
  for (int i = 0; i < 6; i += 2) {
    char from[16], to[16];
    snprintf(from, sizeof from, "%u", pw_node_of(&pw_ends[i]));
    snprintf(to, sizeof to, "%u", pw_node_of(&pw_ends[i + 1]));
    struct spa_dict_item items[] = {{PW_KEY_LINK_OUTPUT_NODE, from}, {PW_KEY_LINK_INPUT_NODE, to}};
    struct spa_dict d = SPA_DICT_INIT(items, 2);
    pw_links[i / 2] = pw_core_create_object(core, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &d, 0);
    if (!pw_links[i / 2]) return "the private daemon refused a link";
  }
  pw_iterate(loop, 500); /* warm: the first cycles run outside the window */
  atomic_store(&pw_window, 1);
  /* 400 cycles of 256 frames at 48 kHz are about 2.2 s; 20 s is a daemon that stopped */
  for (int t = 0; t < 200 && pw_short(); t++) pw_iterate(loop, 100);
  atomic_store(&pw_window, 0);
  pw_iterate(loop, 50);
  if (atomic_load(&pw_off_thread)) return "a process callback ran off the client's data loop";
  return pw_short();
}

static int pw_clean; /* the wanted cases the last measure read clean */

/* The private directory, removed with everything the arm and its daemon left in it. */
static void pw_remove(const char *dir) {
  const char *const LEFT[] = {"pipewire.conf", "client.conf", "omx-rt-gate-arm", "omx-rt-gate-arm.lock",
                              "omx-rt-gate-arm-manager", "omx-rt-gate-arm-manager.lock"};
  char path[256];
  for (size_t i = 0; i < sizeof LEFT / sizeof LEFT[0]; i++) {
    snprintf(path, sizeof path, "%s/%s", dir, LEFT[i]);
    unlink(path);
  }
  rmdir(dir);
}

/* Prints the line of each wanted case. 1 when every one is clean (or SKIPPED, PipeWire being absent), 0 when one
 * allocated or entered the kernel, -1 when PipeWire is here and could not be measured. */
static int measure_pipewire(const int want[PW_CASES], int plant) {
  char dir[] = "/tmp/omx-rt-gate-arm-pw-XXXXXX";
  const char *why = NULL;
  pid_t daemon;
  int status = 0, ok = 1;
  pw_plant = plant;
  pw_clean = 0;
  memset((void *)pw_tally, 0, sizeof pw_tally);
  if (!mkdtemp(dir) || !pw_write(dir, "pipewire.conf", PW_DAEMON_CONF) || !pw_write(dir, "client.conf", PW_CLIENT_CONF))
    why = "no scratch directory for the private daemon";
  setenv("PIPEWIRE_RUNTIME_DIR", dir, 1);
  setenv("PIPEWIRE_CONFIG_DIR", dir, 1);
  setenv("PIPEWIRE_REMOTE", "omx-rt-gate-arm", 1);
  unsetenv("PIPEWIRE_CORE");
  unsetenv("PIPEWIRE_LATENCY");
  unsetenv("PIPEWIRE_PROPS");
  char *argv[] = {"pipewire", NULL};
  if (!why && posix_spawnp(&daemon, "pipewire", NULL, NULL, argv, environ) != 0) {
    for (int c = 0; c < PW_CASES; c++)
      if (want[c]) printf("SKIPPED %s no pipewire to start a private daemon\n", PW_CASE[c]);
    pw_remove(dir);
    return 1;
  }
  if (!why) {
    pw_init(NULL, NULL);
    struct pw_main_loop *loop = pw_main_loop_new(NULL);
    struct pw_context *context = loop ? pw_context_new(pw_main_loop_get_loop(loop), NULL, 0) : NULL;
    struct pw_core *core = NULL;
    int gone = 0;
    for (int t = 0; context && t < 100 && !core && !gone; t++) {
      gone = waitpid(daemon, &status, WNOHANG) == daemon;
      if (!gone && !(core = pw_context_connect(context, NULL, 0))) usleep(100000);
    }
    why = !context ? "no client context" : gone ? "the private daemon died before serving"
          : !core  ? "the private daemon did not come up in 10 s" : pw_serve(loop, context, core);
    printf("pipewire: library %s, headers %s\n", pw_get_library_version(), pw_get_headers_version());
    for (int i = 0; i < 6; i++) {
      if (pw_ends[i].filter) pw_filter_destroy(pw_ends[i].filter);
      if (pw_ends[i].stream) pw_stream_destroy(pw_ends[i].stream);
    }
    memset(pw_ends, 0, sizeof pw_ends);
    for (int i = 0; i < 3; i++)
      if (pw_links[i]) pw_proxy_destroy(pw_links[i]);
    memset(pw_links, 0, sizeof pw_links);
    if (core) pw_core_disconnect(core);
    if (context) pw_context_destroy(context);
    if (loop) pw_main_loop_destroy(loop);
    if (!gone) {
      kill(daemon, SIGTERM);
      waitpid(daemon, NULL, 0);
    }
  }
  for (int c = 0; c < PW_CASES; c++) {
    if (!want[c]) continue;
    if (why) {
      printf("FAILED %s %s\n", PW_CASE[c], why);
      ok = -1;
      continue;
    }
    long calls = 0, allocated = 0, entered = 0;
    for (int d = 0; d < 2; d++) {
      calls += atomic_load(&pw_tally[c][d].calls);
      allocated += atomic_load(&pw_tally[c][d].allocations);
      entered += atomic_load(&pw_tally[c][d].syscalls);
    }
    printf("%s %s calls=%ld allocations=%ld syscalls=", allocated ? "ALLOCATES" : entered ? "ENTERS-KERNEL" : "measured",
           PW_CASE[c], calls, allocated);
    if (atomic_load(&pw_dispatch)) printf("%ld\n", entered);
    else printf("uncounted\n");
    if (allocated || entered) ok = ok < 0 ? ok : 0;
    else pw_clean++;
  }
  pw_remove(dir);
  return ok;
}
#else
static int measure_pipewire(const int want[PW_CASES], int plant) {
  (void)plant;
  for (int c = 0; c < PW_CASES; c++)
    if (want[c]) printf("SKIPPED %s built without PipeWire (no libpipewire-0.3.pc)\n", PW_CASE[c]);
  return 1;
}
#endif

#endif /* OMX_RT_GATE_EXTERNALS_ARM_PIPEWIRE_H */
