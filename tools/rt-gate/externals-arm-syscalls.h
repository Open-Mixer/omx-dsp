// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com>
/*
 * externals-arm-syscalls.h — the system call counter of externals-arm.c. Included by that file alone.
 *
 * The kernel counts: with syscall user dispatch armed on a thread (sys_count_here), the first system call after
 * SYS_SHUT raises SIGSYS there instead of entering the kernel; the handler counts it in sys_entered, makes it and lets
 * the rest through until the next SYS_SHUT. So the count is of the windows that made at least one, which also covers a
 * wait: nothing blocks without entering the kernel. x86_64 only: elsewhere sys_count_here answers 0 and nothing counts.
 */
#ifndef OMX_RT_GATE_EXTERNALS_ARM_SYSCALLS_H
#define OMX_RT_GATE_EXTERNALS_ARM_SYSCALLS_H
#include <errno.h>
#include <linux/prctl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

static _Thread_local volatile char sys_selector;
static _Thread_local volatile long sys_entered;

#if defined(__x86_64__) && defined(PR_SET_SYSCALL_USER_DISPATCH)
#include <ucontext.h>
static void sys_on_call(int sig, siginfo_t *si, void *uc) {
  (void)sig;
  sys_selector = SYSCALL_DISPATCH_FILTER_ALLOW;
  sys_entered++;
  int saved = errno;
  greg_t *g = ((ucontext_t *)uc)->uc_mcontext.gregs;
  long r = syscall(si->si_syscall, g[REG_RDI], g[REG_RSI], g[REG_RDX], g[REG_R10], g[REG_R8], g[REG_R9]);
  g[REG_RAX] = r == -1 ? -errno : r;
  errno = saved;
}
static int sys_count_here(void) {
  struct sigaction sa = {.sa_sigaction = sys_on_call, .sa_flags = SA_SIGINFO};
  sigset_t s;
  sigemptyset(&s);
  sigaddset(&s, SIGSYS);
  return sigaction(SIGSYS, &sa, NULL) == 0 && pthread_sigmask(SIG_UNBLOCK, &s, NULL) == 0 &&
         prctl(PR_SET_SYSCALL_USER_DISPATCH, PR_SYS_DISPATCH_ON, 0, 0, &sys_selector) == 0;
}
#define SYS_SHUT() (sys_selector = SYSCALL_DISPATCH_FILTER_BLOCK)
#define SYS_LET() (sys_selector = SYSCALL_DISPATCH_FILTER_ALLOW)
#else
static int sys_count_here(void) { return 0; }
#define SYS_SHUT() ((void)0)
#define SYS_LET() ((void)0)
#endif

#endif
