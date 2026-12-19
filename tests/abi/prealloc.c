// SPDX-License-Identifier: GPL-3.0-or-later

// fcntl F_PREALLOCATE (space for a file before it is written: SQLite, CoreData and the media
// writers ask it) and F_SINGLE_WRITER (a hint that one writer writes the file). What is
// answered, what fst_bytesalloc says, and that the file's size does not move.
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "abi.h"

static void prealloc(const char* key, int fd, unsigned flags, int mode, off_t off, off_t len) {
  fstore_t fs;
  memset(&fs, 0, sizeof fs);
  fs.fst_flags = flags;
  fs.fst_posmode = mode;
  fs.fst_offset = off;
  fs.fst_length = len;
  errno = 0;
  int r = fcntl(fd, F_PREALLOCATE, &fs);
  struct stat st;
  fstat(fd, &st);
  REC(key, "r=%d errno=%d allocated %s, size %lld", r, r ? errno : 0,
      fs.fst_bytesalloc >= len && len > 0 ? "all of it" : fs.fst_bytesalloc ? "some" : "none", (long long)st.st_size);
}

int main(void) {
  const char* tmp = getenv("TMPDIR");
  char path[1024];
  snprintf(path, sizeof path, "%s/abi-prealloc.XXXXXX", tmp && *tmp ? tmp : "/tmp");
  int fd = mkstemp(path);
  prealloc("1 MB past the end", fd, F_ALLOCATEALL, F_PEOFPOSMODE, 0, 1 << 20);
  prealloc("1 MB, contiguous", fd, F_ALLOCATECONTIG | F_ALLOCATEALL, F_PEOFPOSMODE, 0, 1 << 20);
  write(fd, "abc", 3);
  prealloc("after a write", fd, 0, F_PEOFPOSMODE, 0, 1 << 16);
  prealloc("by volume position", fd, F_ALLOCATEALL, F_VOLPOSMODE, 0, 1 << 16);
  prealloc("posmode 1", fd, F_ALLOCATEALL, 1, 0, 1 << 16);
  prealloc("posmode 0", fd, F_ALLOCATEALL, 0, 0, 1 << 16);
  prealloc("length 0", fd, F_ALLOCATEALL, F_PEOFPOSMODE, 0, 0);
  prealloc("length -1", fd, F_ALLOCATEALL, F_PEOFPOSMODE, 0, -1);
  int ro = open(path, O_RDONLY);
  prealloc("read only", ro, F_ALLOCATEALL, F_PEOFPOSMODE, 0, 1 << 16);
  int p[2];
  pipe(p);
  prealloc("a pipe", p[1], F_ALLOCATEALL, F_PEOFPOSMODE, 0, 1 << 16);

  errno = 0;
  int r = fcntl(fd, F_SINGLE_WRITER, 1);
  REC("single writer on", "r=%d errno=%d", r, r ? errno : 0);
  errno = 0;
  r = fcntl(fd, F_SINGLE_WRITER, 0);
  REC("single writer off", "r=%d errno=%d", r, r ? errno : 0);
  errno = 0;
  r = fcntl(p[1], F_SINGLE_WRITER, 1);
  REC("single writer, a pipe", "r=%d errno=%d", r, r ? errno : 0);
  unlink(path);
  ABI_END();
  return 0;
}
