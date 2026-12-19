// SPDX-License-Identifier: GPL-3.0-or-later

// kevent EVFILT_VNODE: what is reported of a file and of a directory being changed. Dispatch
// sources that watch a file (DISPATCH_SOURCE_TYPE_VNODE), NSFilePresenter's and preference
// reloads are built on it. For each change: the notes (NOTE_*) that came, asked for all of them.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/stat.h>
#include <sys/time.h>

#include "abi.h"

#define ALL (NOTE_DELETE | NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_LINK | NOTE_RENAME | NOTE_REVOKE)

static int kq;

// The notes reported for ident `fd` within a while, gathered until none come for 200 ms.
static void notes(const char* key, int fd) {
  unsigned got = 0;
  int events = 0;
  struct timespec ts = {1, 0};
  for (;;) {
    struct kevent ev;
    int n = kevent(kq, NULL, 0, &ev, 1, &ts);
    if (n <= 0) break;
    if ((int)ev.ident == fd) {
      got |= ev.fflags;
      ++events;
    }
    ts.tv_sec = 0;
    ts.tv_nsec = 200000000;
  }
  char s[128] = "";
  if (!got) strcpy(s, "none");
  if (got & NOTE_DELETE) strcat(s, "delete ");
  if (got & NOTE_WRITE) strcat(s, "write ");
  if (got & NOTE_EXTEND) strcat(s, "extend ");
  if (got & NOTE_ATTRIB) strcat(s, "attrib ");
  if (got & NOTE_LINK) strcat(s, "link ");
  if (got & NOTE_RENAME) strcat(s, "rename ");
  if (got & NOTE_REVOKE) strcat(s, "revoke ");
  size_t l = strlen(s);
  if (l && s[l - 1] == ' ') s[l - 1] = 0;
  REC(key, "%s", s);
}

static void watch(int fd) {
  struct kevent ev;
  EV_SET(&ev, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, ALL, 0, NULL);
  int r = kevent(kq, &ev, 1, NULL, 0, NULL);
  if (r) REC("watch", "r=%d errno=%d", r, errno);
}

int main(void) {
  const char* tmp = getenv("TMPDIR");
  char dir[PATH_MAX], f[PATH_MAX + 16], g[PATH_MAX + 16], sub[PATH_MAX + 16], h[PATH_MAX + 16];
  snprintf(dir, sizeof dir, "%s/abi-vnodenote.XXXXXX", tmp && *tmp ? tmp : "/tmp");
  mkdtemp(dir);
  snprintf(f, sizeof f, "%s/f", dir);
  snprintf(g, sizeof g, "%s/g", dir);
  snprintf(h, sizeof h, "%s/h", dir);
  snprintf(sub, sizeof sub, "%s/sub", dir);
  kq = kqueue();

  // A file.
  int fd = open(f, O_CREAT | O_RDWR, 0644);
  watch(fd);
  notes("file, nothing done", fd);
  write(fd, "hello", 5);
  notes("file, appended to", fd);
  pwrite(fd, "J", 1, 0);
  notes("file, written within", fd);
  ftruncate(fd, 2);
  notes("file, made shorter", fd);
  ftruncate(fd, 8192);
  notes("file, made longer", fd);
  fchmod(fd, 0600);
  notes("file, mode changed", fd);
  int other = open(f, O_WRONLY | O_APPEND);
  write(other, "x", 1);
  close(other);
  notes("file, written through another descriptor", fd);
  link(f, h);
  notes("file, linked", fd);
  unlink(h);
  notes("file, link removed", fd);
  rename(f, g);
  notes("file, renamed", fd);
  unlink(g);
  notes("file, removed", fd);
  close(fd);

  // A directory.
  int dfd = open(dir, O_RDONLY);
  watch(dfd);
  notes("directory, nothing done", dfd);
  int c = open(f, O_CREAT | O_RDWR, 0644);
  notes("directory, a file made in it", dfd);
  write(c, "abc", 3);
  close(c);
  notes("directory, its file written", dfd);
  rename(f, g);
  notes("directory, its file renamed", dfd);
  unlink(g);
  notes("directory, its file removed", dfd);
  mkdir(sub, 0755);
  notes("directory, a directory made in it", dfd);
  rmdir(sub);
  notes("directory, that directory removed", dfd);
  chmod(dir, 0700);
  notes("directory, mode changed", dfd);
  close(dfd);
  rmdir(dir);
  ABI_END();
  return 0;
}
