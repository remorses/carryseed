// SPDX-License-Identifier: GPL-3.0-or-later

// proc_pidinfo PROC_PIDREGIONPATHINFO: the memory region at an address, or the first one above
// it, with the file it maps (struct proc_regionwithpathinfo: a proc_regioninfo of 96 bytes,
// then a vnode_info_path). Process inspectors and memory tools walk a process's regions so.
// Recorded for a mapped file (at its start and further in), anonymous memory, a hole, the
// program itself, the shared cache, past the end, a short buffer, and a child's mapping.
//
// The iOS SDK has neither <libproc.h> nor <sys/proc_info.h>: the flavor and the offsets are
// those of XNU's bsd/sys/proc_info.h (pri_protection 0, pri_offset 16, pri_address 80,
// pri_size 88; the vnode_info_path at 96: its inode at +8, vi_type at +136, the path at +152).
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "abi.h"

extern int proc_pidinfo(int pid, int flavor, uint64_t arg, void* buffer, int buffersize);

enum { REGIONPATHINFO = 8, SIZE = 1272, VIP = 96 };

static uint8_t b[SIZE + 64];

static uint64_t u64(int off) {
  uint64_t v;
  memcpy(&v, b + off, 8);
  return v;
}
static uint32_t u32(int off) {
  uint32_t v;
  memcpy(&v, b + off, 4);
  return v;
}
static const char* path(void) { return (const char*)b + VIP + 152; }

static int query(int pid, uint64_t at) {
  memset(b, 0, sizeof b);
  errno = 0;
  return proc_pidinfo(pid, REGIONPATHINFO, at, b, SIZE);
}

int main(void) {
  pid_t self = getpid();
  long page = getpagesize();
  const char* tmp = getenv("TMPDIR");
  char file[PATH_MAX], real[PATH_MAX];
  snprintf(file, sizeof file, "%s/abi-regionpath.XXXXXX", tmp && *tmp ? tmp : "/tmp");
  int fd = mkstemp(file);
  size_t flen = 4 * (size_t)page;
  char* junk = calloc(1, flen);
  write(fd, junk, flen);
  realpath(file, real);
  struct stat st;
  fstat(fd, &st);

  // A file, read only.
  char* m = mmap(NULL, flen, PROT_READ, MAP_PRIVATE, fd, 0);
  int r = query(self, (uint64_t)m + 100);
  REC("file", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  REC("file region", "at the mapping %s, size %s, protection %u, offset %llu", u64(80) == (uint64_t)m ? "yes" : "no",
      u64(88) == flen ? "the file's" : "other", u32(0), (unsigned long long)u64(16));
  REC("file vnode", "path %s, inode %s, type %u", strcmp(path(), real) ? "differs" : "the file's",
      u64(VIP + 8) == (uint64_t)st.st_ino ? "the file's" : "other", u32(VIP + 136));

  // Further into the file.
  char* m2 = mmap(NULL, 2 * (size_t)page, PROT_READ, MAP_PRIVATE, fd, page);
  r = query(self, (uint64_t)m2);
  REC("file at a page in", "r=%d offset %s, path %s", r, u64(16) == (uint64_t)page ? "a page" : "other",
      strcmp(path(), real) ? "differs" : "the file's");

  // Anonymous memory: no file.
  char* a = mmap(NULL, 4 * (size_t)page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  a[0] = 1;
  r = query(self, (uint64_t)a);
  REC("anonymous", "r=%d covers it %s, protection %u, path %s, type %u", r,
      u64(80) <= (uint64_t)a && u64(80) + u64(88) >= (uint64_t)a + 4 * page ? "yes" : "no", u32(0),
      path()[0] ? "some" : "none", u32(VIP + 136));

  // A hole: the region above it is answered.
  char* h = mmap(NULL, 3 * (size_t)page, PROT_READ, MAP_PRIVATE, fd, 0);
  munmap(h + page, page);
  r = query(self, (uint64_t)h + page);
  REC("hole", "r=%d the region above %s", r, u64(80) == (uint64_t)h + 2 * page ? "yes" : "no");

  // The program and a library of the shared cache.
  Dl_info di;
  char exe[PATH_MAX], exe_real[PATH_MAX];
  uint32_t exe_len = sizeof exe;
  _NSGetExecutablePath(exe, &exe_len);
  realpath(exe, exe_real);
  dladdr((void*)&main, &di);
  r = query(self, (uint64_t)di.dli_fbase);
  REC("the program", "r=%d path %s, protection %u", r, strcmp(path(), exe_real) ? "differs" : "the program's",
      u32(0));
  dladdr((void*)&printf, &di);
  r = query(self, (uint64_t)di.dli_fbase);
  // The shared cache is a submap of its own, which names no file.
  REC("printf's library", "r=%d path %s", r, path()[0] ? "some" : "none");

  // Past every region; a buffer too short.
  r = query(self, 0xfffffffffff00000ull);
  REC("past the end", "r=%d errno=%d", r, r > 0 ? 0 : errno);
  errno = 0;
  r = proc_pidinfo(self, REGIONPATHINFO, (uint64_t)m, b, SIZE - 1);
  REC("a byte short", "r=%d errno=%d", r, r > 0 ? 0 : errno);

  // A child's: the file mapped before it was forked.
  int go[2];
  pipe(go);
  fflush(stdout);
  pid_t kid = fork();
  if (kid == 0) {
    char c;
    read(go[0], &c, 1);
    _exit(0);
  }
  r = query(kid, (uint64_t)m);
  REC("child's file", "r=%d at the mapping %s, path %s", r, u64(80) == (uint64_t)m ? "yes" : "no",
      strcmp(path(), real) ? "differs" : "the file's");
  write(go[1], "x", 1);
  int status;
  waitpid(kid, &status, 0);

  unlink(file);
  ABI_END();
  return 0;
}
