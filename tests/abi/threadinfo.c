// SPDX-License-Identifier: GPL-3.0-or-later

// Mach thread_info: what a thread is (THREAD_BASIC_INFO), who it is (THREAD_IDENTIFIER_INFO),
// both with its name (THREAD_EXTENDED_INFO), for the calling thread and for another one,
// waiting and then suspended. Process viewers, crash reporters and profilers read threads so;
// CoreFoundation and libdispatch ask the calling thread's. The counts a short or long buffer
// is answered with, and an unknown flavor, are recorded too.
#include <mach/mach.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "abi.h"

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int ready, done;
static volatile int spin_go = 1;
static mach_port_t worker_port;
static uint64_t worker_tsd;

static uint64_t tsd_self(void) {
  uint64_t v;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(v));
  return v & ~7ull;  // the low bits hold the CPU number on XNU
}

static void* waiter(void* arg) {
  (void)arg;
  pthread_setname_np("abi-waiter");
  pthread_mutex_lock(&mu);
  worker_port = mach_thread_self();
  worker_tsd = tsd_self();
  ready = 1;
  pthread_cond_broadcast(&cv);
  while (!done) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  return NULL;
}

static void* spinner(void* arg) {
  (void)arg;
  pthread_mutex_lock(&mu);
  worker_port = mach_thread_self();
  ready = 1;
  pthread_cond_broadcast(&cv);
  pthread_mutex_unlock(&mu);
  while (spin_go) {}
  return NULL;
}

static const char* state_name(int s) {
  switch (s) {
    case TH_STATE_RUNNING: return "running";
    case TH_STATE_STOPPED: return "stopped";
    case TH_STATE_WAITING: return "waiting";
    case TH_STATE_UNINTERRUPTIBLE: return "uninterruptible";
    case TH_STATE_HALTED: return "halted";
    default: return "other";
  }
}

// The basic and extended records of `t` under `who`.
static void basic(const char* who, thread_act_t t) {
  char key[96];
  struct thread_basic_info bi;
  mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
  kern_return_t kr = thread_info(t, THREAD_BASIC_INFO, (thread_info_t)&bi, &n);
  snprintf(key, sizeof key, "%s basic", who);
  REC(key, "kr %d count %u", kr, n);
  if (kr) return;
  snprintf(key, sizeof key, "%s basic state", who);
  REC(key, "%s, policy %d, suspended %d, flags %#x", state_name(bi.run_state), bi.policy, bi.suspend_count,
      bi.flags);
  struct thread_extended_info ei;
  n = THREAD_EXTENDED_INFO_COUNT;
  kr = thread_info(t, THREAD_EXTENDED_INFO, (thread_info_t)&ei, &n);
  snprintf(key, sizeof key, "%s extended", who);
  REC(key, "kr %d count %u", kr, n);
  if (kr) return;
  snprintf(key, sizeof key, "%s extended state", who);
  REC(key, "%s, policy %d, name \"%.64s\"", state_name(ei.pth_run_state), ei.pth_policy, ei.pth_name);
}

static void identifier(const char* who, thread_act_t t, pthread_t pt, uint64_t tsd) {
  char key[96];
  struct thread_identifier_info ii;
  mach_msg_type_number_t n = THREAD_IDENTIFIER_INFO_COUNT;
  kern_return_t kr = thread_info(t, THREAD_IDENTIFIER_INFO, (thread_info_t)&ii, &n);
  snprintf(key, sizeof key, "%s identifier", who);
  REC(key, "kr %d count %u", kr, n);
  if (kr) return;
  uint64_t tid = 0;
  pthread_threadid_np(pt, &tid);
  snprintf(key, sizeof key, "%s id is pthread_threadid_np's", who);
  REC(key, "%s", ii.thread_id == tid ? "yes" : "no");
  snprintf(key, sizeof key, "%s handle is its thread pointer", who);
  REC(key, "%s", ii.thread_handle == tsd ? "yes" : "no");
  snprintf(key, sizeof key, "%s dispatch_qaddr", who);
  if (ii.dispatch_qaddr >= ii.thread_handle && ii.dispatch_qaddr - ii.thread_handle < 4096)
    REC(key, "handle + %llu", (unsigned long long)(ii.dispatch_qaddr - ii.thread_handle));
  else
    REC(key, "%s", ii.dispatch_qaddr ? "elsewhere" : "none");
}

int main(void) {
  thread_act_t self = mach_thread_self();
  pthread_setname_np("abi-main");
  for (volatile int i = 0; i < 20000000; ++i) {}

  basic("self", self);
  identifier("self", self, pthread_self(), tsd_self());

  struct thread_basic_info bi;
  mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
  thread_info(self, THREAD_BASIC_INFO, (thread_info_t)&bi, &n);
  REC("self user time after a loop", "%s", bi.user_time.seconds || bi.user_time.microseconds ? "some" : "none");

  // Counts: one short is refused, a longer one is cut to the record.
  n = THREAD_BASIC_INFO_COUNT - 1;
  REC("basic, one short", "kr %d", thread_info(self, THREAD_BASIC_INFO, (thread_info_t)&bi, &n));
  integer_t big[64];
  n = 64;
  kern_return_t kr = thread_info(self, THREAD_BASIC_INFO, big, &n);
  REC("basic, room for 64", "kr %d count %u", kr, n);
  n = THREAD_IDENTIFIER_INFO_COUNT - 1;
  REC("identifier, one short", "kr %d", thread_info(self, THREAD_IDENTIFIER_INFO, big, &n));
  n = THREAD_EXTENDED_INFO_COUNT - 1;
  REC("extended, one short", "kr %d", thread_info(self, THREAD_EXTENDED_INFO, big, &n));
  n = 64;
  REC("flavor 999", "kr %d", thread_info(self, 999, big, &n));

  // Another thread, waiting on a condition.
  pthread_t w;
  pthread_create(&w, NULL, waiter, NULL);
  pthread_mutex_lock(&mu);
  while (!ready) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  // Until it waits in the condition (the mutex is free again once it does).
  for (int i = 0; i < 400; ++i) {
    n = THREAD_BASIC_INFO_COUNT;
    if (thread_info(worker_port, THREAD_BASIC_INFO, (thread_info_t)&bi, &n) == 0 && bi.run_state == TH_STATE_WAITING)
      break;
    usleep(5000);
  }
  basic("waiter", worker_port);
  identifier("waiter", worker_port, w, worker_tsd);
  REC("waiter suspend", "kr %d", thread_suspend(worker_port));
  n = THREAD_BASIC_INFO_COUNT;
  thread_info(worker_port, THREAD_BASIC_INFO, (thread_info_t)&bi, &n);
  REC("waiter suspended", "suspended %d", bi.suspend_count);
  REC("waiter resume", "kr %d", thread_resume(worker_port));
  pthread_mutex_lock(&mu);
  done = 1;
  pthread_cond_broadcast(&cv);
  pthread_mutex_unlock(&mu);
  pthread_join(w, NULL);

  // A thread running guest code, then suspended there.
  ready = 0;
  pthread_t s;
  pthread_create(&s, NULL, spinner, NULL);
  pthread_mutex_lock(&mu);
  while (!ready) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  usleep(20000);
  n = THREAD_BASIC_INFO_COUNT;
  thread_info(worker_port, THREAD_BASIC_INFO, (thread_info_t)&bi, &n);
  REC("spinner state", "%s", state_name(bi.run_state));
  REC("spinner suspend", "kr %d", thread_suspend(worker_port));
  usleep(20000);
  n = THREAD_BASIC_INFO_COUNT;
  thread_info(worker_port, THREAD_BASIC_INFO, (thread_info_t)&bi, &n);
  REC("spinner suspended", "%s, suspended %d", state_name(bi.run_state), bi.suspend_count);
  thread_resume(worker_port);
  spin_go = 0;
  pthread_join(s, NULL);

  ABI_END();
  return 0;
}
