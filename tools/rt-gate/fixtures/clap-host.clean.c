/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> */
/* A CLAP process that asks its host for a main-thread callback, a restart and more processing: the three requests
 * clap/host.h marks [thread-safe]. Green. A host call CLAP keeps for the main thread is red (clap-host.c). */
// abi: clap
// expect: 0
#include "clap-mini.h"
struct plug { const clap_host_t *host; };
static clap_process_status process(const clap_plugin_t *plugin, const clap_process_t *pr) {
  struct plug *p = plugin->plugin_data; (void)pr;
  p->host->request_callback(p->host);
  p->host->request_restart(p->host);
  p->host->request_process(p->host);
  return 0;
}
const clap_plugin_t fixture_plugin = {.process = process};
