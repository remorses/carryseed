// SPDX-License-Identifier: GPL-3.0-or-later

// A file mapped past its end: the rest of the page the file ends in reads as zeros, for a
// private mapping and a shared one, read-only or writable. Pages are 16 KiB here; under a
// kernel whose own pages are 4 KiB, the ones of that page wholly past the end must not fault.
// (Pages past that one fault, SIGBUS, which this test does not reach for.)
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "abi.h"

static void look(const char* key, int fd, size_t size, int prot, int flags) {
  size_t page = (size_t)getpagesize();
  size_t end = (size + page - 1) / page * page;
  unsigned char* m = mmap(NULL, end + page, prot, flags, fd, 0);
  if (m == MAP_FAILED) {
    REC(key, "mmap errno=%d", errno);
    return;
  }
  size_t at[] = {size - 1, size, (size | 4095) + 1, end - 1};
  char line[160];
  int n = 0;
  for (size_t i = 0; i < sizeof at / sizeof at[0]; ++i)
    n += snprintf(line + n, sizeof line - n, "%s+%zd=%d", i ? " " : "", (ssize_t)(at[i] - size), m[at[i]]);
  REC(key, "page %zu %s", page, line);
  munmap(m, end + page);
}

int main(void) {
  const char* dir = getenv("TMPDIR");
  char path[256];
  snprintf(path, sizeof path, "%s/abi-mmapeof-XXXXXX", dir && *dir ? dir : "/tmp");
  int fd = mkstemp(path);
  if (fd < 0) {
    REC("file", "errno=%d", errno);
    return 1;
  }
  unlink(path);
  // 25864 bytes: an ASTC image's size; ends 1144 bytes into its fourth 4 KiB page of seven.
  static unsigned char b[25864];
  memset(b, 7, sizeof b);
  if (write(fd, b, sizeof b) != (ssize_t)sizeof b) REC("write", "errno=%d", errno);
  look("private, read", fd, sizeof b, PROT_READ, MAP_PRIVATE);
  look("private, read and write", fd, sizeof b, PROT_READ | PROT_WRITE, MAP_PRIVATE);
  look("shared, read", fd, sizeof b, PROT_READ, MAP_SHARED);
  close(fd);
  ABI_END();
  return 0;
}
