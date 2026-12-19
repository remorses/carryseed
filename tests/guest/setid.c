// SPDX-License-Identifier: GPL-3.0-or-later

// Set-user-ID and set-group-ID programs: a program whose mode has S_ISUID runs with its
// owner as the effective user, whoever starts it (sudo, su and passwd are such, root's), and
// with S_ISGID its group as the effective group. The real ids stay the caller's, the saved
// ids are the new effective ones (so the program can drop to the real ids and come back), and
// issetugid answers 1. Without the bits nothing changes and issetugid answers 0.
//
// As root, this test copies itself, gives the copy to user 502 with mode 06755, and runs it as
// user 501; then makes the copy 0755 and runs it again.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum { kCaller = 501, kOwner = 502 };
static const char kCopy[] = "/private/var/tmp/setid-copy";

static int child(int setid) {
  uid_t ruid = getuid(), euid = geteuid();
  gid_t rgid = getgid(), egid = getegid();
  int sugid = issetugid();
  printf("child (%s): uid %u euid %u gid %u egid %u issetugid %d\n", setid ? "06755" : "0755", ruid, euid, rgid,
         egid, sugid);
  if (!setid) return ruid == kCaller && euid == kCaller && rgid == kCaller && egid == kCaller && sugid == 0 ? 0 : 1;
  if (ruid != kCaller || euid != kOwner || rgid != kCaller || egid != kOwner || sugid != 1) return 1;
  // The saved id is the owner's: down to the caller and back up again.
  if (seteuid(kCaller) != 0 || geteuid() != kCaller) return printf("child: seteuid(caller) failed\n"), 1;
  if (seteuid(kOwner) != 0 || geteuid() != kOwner) return printf("child: seteuid(owner) failed\n"), 1;
  // Not root: another user's id stays out of reach.
  if (seteuid(0) == 0) return printf("child: seteuid(0) worked\n"), 1;
  return 0;
}

static int copy_self(const char* from) {
  int in = open(from, O_RDONLY);
  if (in < 0) return -1;
  unlink(kCopy);
  int out = open(kCopy, O_WRONLY | O_CREAT | O_EXCL, 0755);
  if (out < 0) return close(in), -1;
  char buf[65536];
  ssize_t n;
  while ((n = read(in, buf, sizeof buf)) > 0)
    if (write(out, buf, (size_t)n) != n) return close(in), close(out), -1;
  close(in);
  close(out);
  return n < 0 ? -1 : 0;
}

static int run_as_caller(const char* mode) {
  pid_t pid = fork();
  if (pid == 0) {
    if (setgid(kCaller) != 0 || setuid(kCaller) != 0) _exit(3);
    char* cargv[] = {(char*)kCopy, "child", (char*)mode, NULL};
    execv(kCopy, cargv);
    _exit(4);
  }
  int status = 0;
  if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return -1;
  return WEXITSTATUS(status);
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc > 2 && !strcmp(argv[1], "child")) return child(!strcmp(argv[2], "setid"));
  if (geteuid() != 0) {
    printf("not root: skipped\n");
    printf("done\n");
    return 0;
  }
  if (issetugid() != 0) return printf("root's own issetugid is %d\n", issetugid()), 1;
  if (copy_self(argv[0]) != 0) return printf("cannot copy %s\n", argv[0]), 1;
  struct stat st;
  if (chown(kCopy, kOwner, kOwner) != 0 || chmod(kCopy, 06755) != 0 || stat(kCopy, &st) != 0)
    return printf("cannot set the copy's owner and mode\n"), 1;
  printf("copy: owner %u group %u mode %o\n", st.st_uid, st.st_gid, st.st_mode & 07777);
  if ((st.st_mode & 07777) != 06755 || st.st_uid != kOwner) return 1;
  int r = run_as_caller("setid");
  printf("06755 copy run as %d: %d\n", kCaller, r);
  if (r != 0) return 1;
  if (chmod(kCopy, 0755) != 0) return 1;
  r = run_as_caller("plain");
  printf("0755 copy run as %d: %d\n", kCaller, r);
  unlink(kCopy);
  if (r != 0) return 1;
  printf("done\n");
  return 0;
}
