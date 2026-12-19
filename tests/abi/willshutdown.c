// SPDX-License-Identifier: GPL-3.0-or-later

// sysctl kern.willshutdown: an int that launchd sets to 1 when it begins to shut the system
// down; while the system runs it reads 0. By name, and by the number its name gives. (Not
// written here: as root, which the tests on a device are, that would begin to shut it down.)
#include <errno.h>
#include <sys/sysctl.h>

#include "abi.h"

int main(void) {
  int v = -1;
  size_t len = sizeof v;
  int r = sysctlbyname("kern.willshutdown", &v, &len, NULL, 0);
  REC("by name", "r=%d errno=%d len %zu value %d", r, r ? errno : 0, len, v);
  int mib[4];
  size_t n = 4;
  r = sysctlnametomib("kern.willshutdown", mib, &n);
  REC("name to number", "r=%d errno=%d", r, r ? errno : 0);
  v = -1;
  len = sizeof v;
  r = sysctl(mib, (u_int)n, &v, &len, NULL, 0);
  REC("by number", "r=%d errno=%d len %zu value %d", r, r ? errno : 0, len, v);
  len = 0;
  r = sysctlbyname("kern.willshutdown", NULL, &len, NULL, 0);
  REC("size only", "r=%d len %zu", r, len);
  ABI_END();
  return 0;
}
