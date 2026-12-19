// SPDX-License-Identifier: GPL-3.0-or-later

// ioctl FIODTYPE: the kind of device a descriptor is (d_type: D_DISK, D_TAPE, D_TTY), which
// stdio and libsystem's isatty-like checks ask; and what it answers on what is no device.
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/filio.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include "abi.h"

static void dtype(const char* key, int fd) {
  int t = -1;
  errno = 0;
  int r = ioctl(fd, FIODTYPE, &t);
  if (r == 0) REC(key, "r=0 type %d", t);
  else REC(key, "r=%d errno=%d", r, errno);
}

int main(void) {
  int null = open("/dev/null", O_RDWR);
  dtype("/dev/null", null);
  int zero = open("/dev/zero", O_RDONLY);
  dtype("/dev/zero", zero);
  int rnd = open("/dev/urandom", O_RDONLY);
  dtype("/dev/urandom", rnd);
  const char* tmp = getenv("TMPDIR");
  char path[1024];
  snprintf(path, sizeof path, "%s/abi-fiodtype.XXXXXX", tmp && *tmp ? tmp : "/tmp");
  int file = mkstemp(path);
  dtype("a file", file);
  unlink(path);
  int dir = open("/", O_RDONLY);
  dtype("a directory", dir);
  int p[2];
  pipe(p);
  dtype("a pipe", p[0]);
  int s = socket(AF_UNIX, SOCK_STREAM, 0);
  dtype("a socket", s);
  int gone = dup(null);
  close(gone);
  dtype("closed", gone);
  ABI_END();
  return 0;
}
