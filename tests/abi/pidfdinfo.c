// SPDX-License-Identifier: GPL-3.0-or-later

// proc_pidfdinfo: one descriptor of a process, PROC_PIDFDVNODEPATHINFO for a file (its open
// flags, offset and path) and PROC_PIDFDSOCKETINFO for a socket (its family, type, protocol,
// kind, and its addresses: a Unix socket's path, a TCP or UDP socket's ports and its TCP
// state). lsof-like tools and process inspectors list a process's files and connections so.
//
// The iOS SDK has neither <libproc.h> nor <sys/proc_info.h>: the call, flavors and offsets are
// those of XNU's bsd/sys/proc_info.h (struct proc_fileinfo, 24 bytes: fi_openflags 0, fi_status
// 4, fi_offset 8, fi_type 16; then a vnode_info_path, its path at 24 + 152; or a socket_info:
// soi_type 152, soi_protocol 156, soi_family 160, soi_kind 232, soi_proto 240, in which a Unix
// socket's address is at 16 and its peer's at 271, an Internet socket's foreign port at 0, local
// port at 4, vflag at 24, and a TCP socket's state at 80).
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "abi.h"

extern int proc_pidfdinfo(int pid, int fd, int flavor, void* buffer, int buffersize);

enum { VNODEPATHINFO = 2, SOCKETINFO = 3, FI = 24, SOI = 24 };
static uint8_t b[2048];

static uint32_t u32(int off) {
  uint32_t v;
  memcpy(&v, b + off, 4);
  return v;
}
static int32_t i32(int off) { return (int32_t)u32(off); }

static int info(int pid, int fd, int flavor) {
  memset(b, 0, sizeof b);
  errno = 0;
  return proc_pidfdinfo(pid, fd, flavor, b, sizeof b);
}

static const char* kind(uint32_t k) {
  switch (k) {
    case 0: return "generic";
    case 1: return "in";
    case 2: return "tcp";
    case 3: return "un";
    default: return "other";
  }
}

int main(void) {
  pid_t self = getpid();
  const char* tmp = getenv("TMPDIR");
  char dir[PATH_MAX], real[PATH_MAX], file[PATH_MAX + 8], sock[PATH_MAX + 8];
  snprintf(dir, sizeof dir, "%s/abi-pidfdinfo.XXXXXX", tmp && *tmp ? tmp : "/tmp");
  mkdtemp(dir);
  realpath(dir, real);
  snprintf(file, sizeof file, "%s/f", real);
  snprintf(sock, sizeof sock, "%s/s", real);

  // A file, read and written, appended to, past its start.
  int fd = open(file, O_CREAT | O_RDWR | O_APPEND, 0600);
  write(fd, "0123456789", 10);
  lseek(fd, 4, SEEK_SET);
  int r = info(self, fd, VNODEPATHINFO);
  REC("file", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  REC("file fileinfo", "openflags %#x, offset %lld, type %d", u32(0) & 0xffff, (long long)*(int64_t*)(b + 8), i32(16));
  REC("file path", "%s", strcmp((char*)b + FI + 152, file) ? "differs" : "the file's");
  int ro = open(file, O_RDONLY | O_CLOEXEC);
  r = info(self, ro, VNODEPATHINFO);
  REC("file, read only, close on exec", "r=%d openflags %#x, status %#x", r, u32(0) & 0xffff, u32(4));
  r = info(self, fd, SOCKETINFO);
  REC("file, as a socket", "r=%d errno=%d", r, r > 0 ? 0 : errno);

  // A Unix socket bound to a path, and a connected pair.
  int us = socket(AF_UNIX, SOCK_STREAM, 0);
  struct sockaddr_un sun;
  memset(&sun, 0, sizeof sun);
  sun.sun_family = AF_UNIX;
  snprintf(sun.sun_path, sizeof sun.sun_path, "%s", sock);
  bind(us, (struct sockaddr*)&sun, sizeof sun);
  listen(us, 1);
  r = info(self, us, SOCKETINFO);
  REC("unix socket", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  struct sockaddr_un* a = (struct sockaddr_un*)(b + SOI + 240 + 16);
  REC("unix socket info", "family %d type %d protocol %d kind %s, address %s", i32(SOI + 160), i32(SOI + 152),
      i32(SOI + 156), kind(u32(SOI + 232)), a->sun_family == AF_UNIX && !strcmp(a->sun_path, sock) ? "its path" : "other");
  r = info(self, us, VNODEPATHINFO);
  REC("unix socket, as a file", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  int pair[2];
  socketpair(AF_UNIX, SOCK_DGRAM, 0, pair);
  r = info(self, pair[0], SOCKETINFO);
  REC("socket pair", "r=%d family %d type %d kind %s", r, i32(SOI + 160), i32(SOI + 152), kind(u32(SOI + 232)));

  // TCP, listening on the loopback; UDP.
  int ts = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in sin;
  memset(&sin, 0, sizeof sin);
  sin.sin_len = sizeof sin;
  sin.sin_family = AF_INET;
  sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  bind(ts, (struct sockaddr*)&sin, sizeof sin);
  listen(ts, 1);
  socklen_t sl = sizeof sin;
  getsockname(ts, (struct sockaddr*)&sin, &sl);
  r = info(self, ts, SOCKETINFO);
  REC("tcp", "r=%d family %d type %d protocol %d kind %s", r, i32(SOI + 160), i32(SOI + 152), i32(SOI + 156),
      kind(u32(SOI + 232)));
  int in = SOI + 240;
  REC("tcp addresses", "local port %s, foreign port %d, vflag %d, local address %s, state %d",
      i32(in + 4) == sin.sin_port ? "its port" : "other", i32(in + 0), b[in + 24],
      !memcmp(b + in + 48 + 12, &sin.sin_addr, 4) ? "the loopback" : "other", i32(in + 80));
  int c = socket(AF_INET, SOCK_STREAM, 0);
  connect(c, (struct sockaddr*)&sin, sizeof sin);
  r = info(self, c, SOCKETINFO);
  REC("tcp, connected", "r=%d foreign port %s, state %d", r, i32(in + 0) == sin.sin_port ? "the server's" : "other",
      i32(in + 80));
  int udp = socket(AF_INET, SOCK_DGRAM, 0);
  r = info(self, udp, SOCKETINFO);
  REC("udp", "r=%d family %d type %d protocol %d kind %s", r, i32(SOI + 160), i32(SOI + 152), i32(SOI + 156),
      kind(u32(SOI + 232)));

  // Not open; a flavor that is no flavor; a buffer too short.
  int gone = dup(fd);
  close(gone);
  r = info(self, gone, VNODEPATHINFO);
  REC("closed", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  r = info(self, fd, 99);
  REC("flavor 99", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  errno = 0;
  r = proc_pidfdinfo(self, fd, VNODEPATHINFO, b, 1199);
  REC("a byte short", "r=%d errno=%d", r, r > 0 ? 0 : errno);

  // A child's: the file, which it was given open.
  int go[2];
  pipe(go);
  fflush(stdout);
  pid_t kid = fork();
  if (kid == 0) {
    char ch;
    read(go[0], &ch, 1);
    _exit(0);
  }
  r = info(kid, fd, VNODEPATHINFO);
  REC("child's file", "r=%d path %s", r, strcmp((char*)b + FI + 152, file) ? "differs" : "the file's");
  r = info(kid, ts, SOCKETINFO);
  REC("child's tcp", "r=%d kind %s, local port %s", r, kind(u32(SOI + 232)), i32(in + 4) == sin.sin_port ? "its port" : "other");
  write(go[1], "x", 1);
  int status;
  waitpid(kid, &status, 0);

  unlink(file);
  unlink(sock);
  rmdir(real);
  ABI_END();
  return 0;
}
