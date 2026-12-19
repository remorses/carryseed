// SPDX-License-Identifier: GPL-3.0-or-later

// proc_pidinfo's threads of a process: PROC_PIDLISTTHREADS (their handles), PROC_PIDLISTTHREADIDS
// (their ids), and one thread's struct proc_threadinfo by handle (PROC_PIDTHREADINFO) or by id
// (PROC_PIDTHREADID64INFO): its state and name. Process inspectors list threads so, for their
// own process and for others.
//
// The iOS SDK has neither <libproc.h> nor <sys/proc_info.h>: the flavors and the layout are
// XNU's bsd/sys/proc_info.h (struct proc_threadinfo, 112 bytes: pth_run_state at 24, pth_name
// at 48). A thread's handle is its thread pointer (as thread_info's THREAD_IDENTIFIER_INFO says).
#include <errno.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "abi.h"

extern int proc_pidinfo(int pid, int flavor, uint64_t arg, void* buffer, int buffersize);

enum { THREADINFO = 5, LISTTHREADS = 6, THREADID64INFO = 15, LISTTHREADIDS = 28, PTI = 112 };

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int ready, done;

static void* worker(void* name) {
  pthread_setname_np((const char*)name);
  pthread_mutex_lock(&mu);
  ++ready;
  pthread_cond_broadcast(&cv);
  while (!done) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  return NULL;
}

static const char* state(int s) {
  return s == 1 ? "running" : s == 2 ? "stopped" : s == 3 ? "waiting" : s == 4 ? "uninterruptible" : "other";
}

static int has(const uint64_t* list, int n, uint64_t v) {
  for (int i = 0; i < n; ++i)
    if (list[i] == v) return 1;
  return 0;
}

// The threads of `pid` under `who`: how many, and whether a thread named `name` is among them.
static void threads_of(const char* who, int pid, const char* name) {
  char key[96];
  uint64_t handles[64], ids[64];
  uint8_t ti[PTI + 16];
  errno = 0;
  int r = proc_pidinfo(pid, LISTTHREADS, 0, handles, sizeof handles);
  int nh = r > 0 ? r / 8 : 0;
  snprintf(key, sizeof key, "%s list", who);
  REC(key, "r=%s errno=%d", r > 0 && r % 8 == 0 ? "whole handles" : "other", r > 0 ? 0 : errno);
  r = proc_pidinfo(pid, LISTTHREADIDS, 0, ids, sizeof ids);
  int ni = r > 0 ? r / 8 : 0;
  snprintf(key, sizeof key, "%s ids", who);
  REC(key, "as many as handles %s", ni == nh ? "yes" : "no");
  int named = 0, by_id = 0, waiting = 0;
  for (int i = 0; i < nh; ++i) {
    memset(ti, 0, sizeof ti);
    if (proc_pidinfo(pid, THREADINFO, handles[i], ti, PTI) == PTI && !strcmp((char*)ti + 48, name)) {
      named = 1;
      waiting = *(int32_t*)(ti + 24) == 3;
    }
  }
  for (int i = 0; i < ni; ++i) {
    memset(ti, 0, sizeof ti);
    if (proc_pidinfo(pid, THREADID64INFO, ids[i], ti, PTI) == PTI && !strcmp((char*)ti + 48, name)) by_id = 1;
  }
  snprintf(key, sizeof key, "%s named thread", who);
  REC(key, "by handle %s, by id %s, waiting %s", named ? "found" : "not found", by_id ? "found" : "not found",
      waiting ? "yes" : "no");
}

int main(void) {
  pid_t self = getpid();
  pthread_t a, b2;
  pthread_create(&a, NULL, worker, "abi-worker-a");
  pthread_create(&b2, NULL, worker, "abi-worker-b");
  pthread_mutex_lock(&mu);
  while (ready < 2) pthread_cond_wait(&cv, &mu);
  pthread_mutex_unlock(&mu);
  usleep(50000);

  uint64_t handles[64], ids[64];
  int r = proc_pidinfo(self, LISTTHREADS, 0, handles, sizeof handles);
  REC("self threads", "%d", r > 0 ? r / 8 : -errno);
  int n = r / 8;
  r = proc_pidinfo(self, LISTTHREADIDS, 0, ids, sizeof ids);
  REC("self thread ids", "%d", r > 0 ? r / 8 : -errno);
  uint64_t tid = 0;
  pthread_threadid_np(a, &tid);
  REC("worker's id listed", "%s", has(ids, r / 8, tid) ? "yes" : "no");

  struct thread_identifier_info ii;
  mach_msg_type_number_t cnt = THREAD_IDENTIFIER_INFO_COUNT;
  thread_info(pthread_mach_thread_np(a), THREAD_IDENTIFIER_INFO, (thread_info_t)&ii, &cnt);
  REC("worker's handle listed", "%s", has(handles, n, ii.thread_handle) ? "yes" : "no");

  uint8_t ti[PTI + 16];
  memset(ti, 0, sizeof ti);
  errno = 0;
  r = proc_pidinfo(self, THREADINFO, ii.thread_handle, ti, PTI);
  REC("worker by handle", "r=%d errno=%d %s, name \"%s\"", r, r > 0 ? 0 : errno, state(*(int32_t*)(ti + 24)), (char*)ti + 48);
  memset(ti, 0, sizeof ti);
  r = proc_pidinfo(self, THREADID64INFO, tid, ti, PTI);
  REC("worker by id", "r=%d %s, name \"%s\"", r, state(*(int32_t*)(ti + 24)), (char*)ti + 48);
  errno = 0;
  r = proc_pidinfo(self, THREADINFO, 0x10, ti, PTI);
  REC("a handle that is none", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  errno = 0;
  r = proc_pidinfo(self, THREADINFO, ii.thread_handle, ti, PTI - 1);
  REC("a byte short", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  errno = 0;
  r = proc_pidinfo(self, LISTTHREADS, 0, handles, 8);
  REC("room for one handle", "r=%d", r);

  threads_of("self", self, "abi-worker-b");

  // A child with a named thread of its own.
  int go[2], back[2];
  pipe(go);
  pipe(back);
  fflush(stdout);
  pid_t kid = fork();
  if (kid == 0) {
    pthread_t k;
    ready = 0;
    done = 0;
    pthread_create(&k, NULL, worker, "abi-kid");
    pthread_mutex_lock(&mu);
    while (ready < 1) pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
    write(back[1], "r", 1);
    char ch;
    read(go[0], &ch, 1);
    _exit(0);
  }
  char ch;
  read(back[0], &ch, 1);
  usleep(50000);
  r = proc_pidinfo(kid, LISTTHREADS, 0, handles, sizeof handles);
  REC("child threads", "%d", r > 0 ? r / 8 : -errno);
  threads_of("child", kid, "abi-kid");
  write(go[1], "x", 1);
  int status;
  waitpid(kid, &status, 0);

  pthread_mutex_lock(&mu);
  done = 1;
  pthread_cond_broadcast(&cv);
  pthread_mutex_unlock(&mu);
  pthread_join(a, NULL);
  pthread_join(b2, NULL);
  ABI_END();
  return 0;
}
