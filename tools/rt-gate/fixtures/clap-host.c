/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> */
/* A CLAP process that has its host rescan the parameters, a call clap/ext/params.h marks [main-thread]: red. */
// abi: clap
// expect: 1
// expect-red: RT-INDIRECT p->params->rescan at fixtures/clap-host.c:11:3 via process[audio]
#include "clap-mini.h"
struct plug { const clap_host_t *host; const clap_host_params_t *params; };
static clap_process_status process(const clap_plugin_t *plugin, const clap_process_t *pr) {
  struct plug *p = plugin->plugin_data; (void)pr;
  p->params->rescan(p->host, 1);
  return 0;
}
const clap_plugin_t fixture_plugin = {.process = process};
