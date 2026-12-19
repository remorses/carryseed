// SPDX-License-Identifier: GPL-3.0-or-later

// proc_pidinfo's PROC_PIDLISTFDS (the descriptors a process has open, each with its kind) and
// PROC_PIDVNODEPATHINFO (its working and root directories, with their paths), for this process
// and for a child. lsof-like tools, process viewers and file managers ask them; Foundation and
// launchd's clients do too.
//
// The iOS SDK has neither <libproc.h> nor <sys/proc_info.h>: the flavors, kinds and offsets
// are those of XNU's bsd/sys/proc_info.h (struct proc_fdinfo, 8 bytes; struct
// proc_vnodepathinfo, 2352 bytes: two vnode_info_path of 1176, each a vnode_info of 152 (a
// vinfo_stat of 136, vi_type at 136) and the path at 152).
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "abi.h"

extern int proc_pidinfo(int pid, int flavor, uint64_t arg, void* buffer, int buffersize);

enum { LISTFDS = 1, VNODEPATHINFO = 9, VPI_SIZE = 2352, VIP_SIZE = 1176, VI_TYPE = 136, VIP_PATH = 152 };
enum { VNODE = 1, SOCKET = 2, KQUEUE = 5, PIPE = 6 };

struct fdi {
  int32_t fd;
  uint32_t type;
};

static struct fdi list[1024];

// The kind PROC_PIDLISTFDS gives `fd` of `pid`: -1 when it is not listed.
static int kind_of(int pid, int fd, int* count) {
  int r = proc_pidinfo(pid, LISTFDS, 0, list, sizeof list);
  if (count) *count = r;
  for (int i = 0; r > 0 && i < r / (int)sizeof(struct fdi); ++i)
    if (list[i].fd == fd) return (int)list[i].type;
  return -1;
}

static const char* kind_name(int k) {
  switch (k) {
    case -1: return "not listed";
    case VNODE: return "vnode";
    case SOCKET: return "socket";
    case KQUEUE: return "kqueue";
    case PIPE: return "pipe";
    default: return "other";
  }
}

// The working directory PROC_PIDVNODEPATHINFO gives `pid`, compared with `want`.
static void cwd_of(const char* who, int pid, const char* want, ino_t want_ino) {
  static uint8_t b[VPI_SIZE + 64];
  char key[96];
  memset(b, 0xa5, sizeof b);
  errno = 0;
  int r = proc_pidinfo(pid, VNODEPATHINFO, 0, b, sizeof b);
  snprintf(key, sizeof key, "%s vnodepathinfo", who);
  REC(key, "r=%d errno=%d", r, r > 0 ? 0 : errno);
  if (r <= 0) return;
  uint64_t ino;
  int32_t type;
  memcpy(&ino, b + 8, 8);
  memcpy(&type, b + VI_TYPE, 4);
  snprintf(key, sizeof key, "%s working directory", who);
  REC(key, "path %s, inode %s, type %d", strcmp((char*)b + VIP_PATH, want) ? "differs" : "the same",
      ino == (uint64_t)want_ino ? "the same" : "differs", type);
  int32_t rtype;
  memcpy(&rtype, b + VIP_SIZE + VI_TYPE, 4);
  int zero = 1;
  for (int i = 0; i < VIP_SIZE; ++i) zero &= b[VIP_SIZE + i] == 0;
  snprintf(key, sizeof key, "%s root directory", who);
  REC(key, "%s", zero ? "all zero" : (b[VIP_SIZE + VIP_PATH] ? "a path" : "no path"));
}

int main(void) {
  pid_t self = getpid();
  const char* tmp = getenv("TMPDIR");
  char dir[PATH_MAX], real[PATH_MAX];
  snprintf(dir, sizeof dir, "%s/abi-fdinfo.XXXXXX", tmp && *tmp ? tmp : "/tmp");
  if (!mkdtemp(dir) || !realpath(dir, real)) {
    REC("temporary directory", "none");
    ABI_END();
    return 0;
  }
  chdir(real);
  struct stat st;
  stat(".", &st);

  // This process's descriptors.
  int file = open("f", O_CREAT | O_RDWR, 0600);
  int p[2];
  pipe(p);
  int s = socket(AF_UNIX, SOCK_STREAM, 0);
  int kq = kqueue();
  int count = 0;
  REC("file", "%s", kind_name(kind_of(self, file, &count)));
  REC("list size", "%s", count > 0 && count % (int)sizeof(struct fdi) == 0 ? "whole records" : "other");
  REC("pipe, read end", "%s", kind_name(kind_of(self, p[0], NULL)));
  REC("pipe, write end", "%s", kind_name(kind_of(self, p[1], NULL)));
  REC("socket", "%s", kind_name(kind_of(self, s, NULL)));
  REC("kqueue", "%s", kind_name(kind_of(self, kq, NULL)));
  close(file);
  REC("file, once closed", "%s", kind_name(kind_of(self, file, NULL)));
  int r = proc_pidinfo(self, LISTFDS, 0, NULL, 0);
  REC("no buffer: room for the list", "%s", r >= count ? "yes" : "no");
  r = proc_pidinfo(self, LISTFDS, 0, list, 2 * sizeof(struct fdi));
  REC("room for two", "r=%d", r);
  int order = 1;
  r = proc_pidinfo(self, LISTFDS, 0, list, sizeof list);
  for (int i = 1; i < r / (int)sizeof(struct fdi); ++i) order &= list[i].fd > list[i - 1].fd;
  REC("in order", "%s", order ? "yes" : "no");

  cwd_of("self", self, real, st.st_ino);
  uint8_t b[VPI_SIZE];
  errno = 0;
  r = proc_pidinfo(self, VNODEPATHINFO, 0, b, VPI_SIZE - 1);
  REC("vnodepathinfo, a byte short", "r=%d errno=%d", r, r > 0 ? 0 : errno);

  // A child, in a directory of its own, with a pipe of its own.
  char sub[PATH_MAX + 4];
  snprintf(sub, sizeof sub, "%s/c", real);
  mkdir(sub, 0700);
  struct stat sst;
  stat(sub, &sst);
  int go[2], back[2];
  pipe(go);
  pipe(back);
  fflush(stdout);
  pid_t kid = fork();
  if (kid == 0) {
    chdir(sub);
    int q[2];
    pipe(q);
    char n = (char)q[0];
    write(back[1], &n, 1);
    read(go[0], &n, 1);
    _exit(0);
  }
  char kq0 = 0;
  read(back[0], &kq0, 1);
  REC("child's pipe", "%s", kind_name(kind_of(kid, kq0, NULL)));
  cwd_of("child", kid, sub, sst.st_ino);
  write(go[1], "x", 1);
  int status;
  waitpid(kid, &status, 0);
  errno = 0;
  r = proc_pidinfo(kid, VNODEPATHINFO, 0, b, sizeof b);
  REC("child, once reaped", "r=%d errno=%d", r, r > 0 ? 0 : errno);

  chdir("/");
  unlink(strcat(strcpy(sub, real), "/f"));
  snprintf(sub, sizeof sub, "%s/c", real);
  rmdir(sub);
  rmdir(real);
  ABI_END();
  return 0;
}
