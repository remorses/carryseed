// SPDX-License-Identifier: GPL-3.0-or-later

// pselect's signal mask: the thread's mask while it waits, its own again after. OpenSSH's sshd
// keeps SIGCHLD blocked and waits for it in pselect with a mask that lets it through; a kernel
// that waits with the thread's own mask leaves the session open after the command ended.
#include <errno.h>
#include <string.h>
#include <sys/select.h>

#include "abi.h"

static volatile sig_atomic_t g_caught;
static volatile sig_atomic_t g_chld_blocked_in_handler;

static void on_chld(int sig) {
  (void)sig;
  g_caught++;
  sigset_t now;
  sigprocmask(SIG_BLOCK, NULL, &now);
  g_chld_blocked_in_handler = sigismember(&now, SIGCHLD);
}

static int chld_blocked(void) {
  sigset_t now;
  sigprocmask(SIG_BLOCK, NULL, &now);
  return sigismember(&now, SIGCHLD);
}

int main(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_chld;
  sigaction(SIGCHLD, &sa, NULL);

  sigset_t chld, none;
  sigemptyset(&chld);
  sigaddset(&chld, SIGCHLD);
  sigemptyset(&none);
  sigprocmask(SIG_BLOCK, &chld, NULL);

  int p[2];
  pipe(p);
  fd_set rd;
  struct timespec ten = {10, 0};

  // A child ends while SIGCHLD is blocked: the signal waits for pselect's mask.
  pid_t pid = fork();
  if (pid == 0) _exit(0);
  int st;
  siginfo_t info;
  waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT);  // not reaped; only to know it ended
  FD_ZERO(&rd);
  FD_SET(p[0], &rd);
  errno = 0;
  int r = pselect(p[0] + 1, &rd, NULL, NULL, &ten, &none);
  REC("pending SIGCHLD, a mask without it", "r=%d errno=%d caught %d", r, r < 0 ? errno : 0, g_caught);
  REC("in the handler, SIGCHLD", "%s", g_chld_blocked_in_handler ? "blocked" : "not blocked");
  REC("after pselect, SIGCHLD", "%s", chld_blocked() ? "blocked" : "not blocked");
  waitpid(pid, &st, 0);

  // A child ends during the wait.
  g_caught = 0;
  pid = fork();
  if (pid == 0) {
    usleep(200000);
    _exit(0);
  }
  FD_ZERO(&rd);
  FD_SET(p[0], &rd);
  errno = 0;
  r = pselect(p[0] + 1, &rd, NULL, NULL, &ten, &none);
  REC("SIGCHLD during the wait", "r=%d errno=%d caught %d", r, r < 0 ? errno : 0, g_caught);
  REC("after that pselect, SIGCHLD", "%s", chld_blocked() ? "blocked" : "not blocked");
  waitpid(pid, &st, 0);

  // A mask that keeps SIGCHLD out: the descriptor answers, the signal stays pending.
  g_caught = 0;
  pid = fork();
  if (pid == 0) _exit(0);
  waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT);
  // The signal follows the child's end: wait until it is pending (two seconds at most).
  sigset_t pend;
  for (int i = 0; i < 200; ++i) {
    sigpending(&pend);
    if (sigismember(&pend, SIGCHLD)) break;
    usleep(10000);
  }
  write(p[1], "x", 1);
  FD_ZERO(&rd);
  FD_SET(p[0], &rd);
  errno = 0;
  r = pselect(p[0] + 1, &rd, NULL, NULL, &ten, &chld);
  REC("pending SIGCHLD, a mask with it, data ready", "r=%d errno=%d readable %d caught %d", r, r < 0 ? errno : 0,
      FD_ISSET(p[0], &rd) ? 1 : 0, g_caught);
  sigpending(&pend);
  REC("still pending", "%d", sigismember(&pend, SIGCHLD));
  sigprocmask(SIG_UNBLOCK, &chld, NULL);
  REC("caught once unblocked", "%d", g_caught);
  waitpid(pid, &st, 0);

  // No mask (NULL): select's behavior, the thread's own mask.
  char c;
  read(p[0], &c, 1);
  struct timespec short_wait = {0, 50000000};
  FD_ZERO(&rd);
  FD_SET(p[0], &rd);
  errno = 0;
  r = pselect(p[0] + 1, &rd, NULL, NULL, &short_wait, NULL);
  REC("no mask, nothing ready", "r=%d errno=%d", r, r < 0 ? errno : 0);
  ABI_END();
  return 0;
}
