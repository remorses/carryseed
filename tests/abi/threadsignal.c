// SPDX-License-Identifier: GPL-3.0-or-later

// __disable_threadsignal, which pthread_exit calls first: no signal is delivered to the
// calling thread from then on (it is ending), so one sent to the process is taken by another
// thread. Recorded: the call's answer, which thread a process signal then reaches, and the
// mask the thread still reports.
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include "abi.h"

extern int __disable_threadsignal(int);

static pthread_t main_thread;
static volatile pthread_t caught_on;
static volatile int caught;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int stage;

static void on_usr1(int sig) {
  (void)sig;
  caught_on = pthread_self();
  caught = 1;
}

static void* worker(void* arg) {
  (void)arg;
  errno = 0;
  int r = __disable_threadsignal(1);
  REC("disable", "r=%d errno=%d", r, r ? errno : 0);
  sigset_t now;
  pthread_sigmask(SIG_BLOCK, NULL, &now);
  REC("mask it reports after", "%s", sigismember(&now, SIGUSR1) ? "SIGUSR1 blocked" : "SIGUSR1 not blocked");
  pthread_mutex_lock(&mu);
  stage = 1;
  pthread_cond_broadcast(&cv);
  while (stage != 2) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  return NULL;
}

int main(void) {
  main_thread = pthread_self();
  signal(SIGUSR1, on_usr1);
  // Only the worker could take SIGUSR1, but for this thread.
  sigset_t usr1;
  sigemptyset(&usr1);
  sigaddset(&usr1, SIGUSR1);
  pthread_t w;
  pthread_create(&w, NULL, worker, NULL);
  pthread_mutex_lock(&mu);
  while (stage != 1) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  // The main thread blocks it while sending: the worker is the only one that could take it.
  pthread_sigmask(SIG_BLOCK, &usr1, NULL);
  kill(getpid(), SIGUSR1);
  usleep(100000);
  REC("while the main thread blocks it", "%s", caught ? (pthread_equal(caught_on, w) ? "the worker took it" : "other") : "pending");
  pthread_sigmask(SIG_UNBLOCK, &usr1, NULL);
  for (int i = 0; i < 100 && !caught; ++i) usleep(10000);
  REC("once the main thread takes it", "%s", caught ? (pthread_equal(caught_on, main_thread) ? "the main thread" : "the worker") : "pending");
  pthread_mutex_lock(&mu);
  stage = 2;
  pthread_cond_broadcast(&cv);
  pthread_mutex_unlock(&mu);
  pthread_join(w, NULL);
  ABI_END();
  return 0;
}
