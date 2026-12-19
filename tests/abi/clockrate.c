// SPDX-License-Identifier: GPL-3.0-or-later

// sysctl kern.clockrate (CTL_KERN, KERN_CLOCKRATE): struct clockinfo, the clock's rates. top,
// ps and process viewers turn tick counts into time with it; CoreFoundation's run loop reads
// it too. By number and by name, and with a buffer too short, which any value is answered
// alike: ENOMEM, with a length of 0.
#include <errno.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/time.h>

#include "abi.h"

int main(void) {
  struct clockinfo ci = {0};
  size_t len = sizeof ci;
  int mib[2] = {CTL_KERN, KERN_CLOCKRATE};
  int r = sysctl(mib, 2, &ci, &len, NULL, 0);
  REC("by number", "r=%d errno=%d len %zu", r, r ? errno : 0, len);
  REC("by number, rates", "hz %d tick %d tickadj %d stathz %d profhz %d", ci.hz, ci.tick, ci.tickadj, ci.stathz,
      ci.profhz);
  struct clockinfo cn = {0};
  len = sizeof cn;
  r = sysctlbyname("kern.clockrate", &cn, &len, NULL, 0);
  REC("by name", "r=%d errno=%d len %zu same %s", r, r ? errno : 0, len, memcmp(&ci, &cn, sizeof ci) ? "no" : "yes");
  len = 0;
  r = sysctl(mib, 2, NULL, &len, NULL, 0);
  REC("size only", "r=%d len %zu", r, len);
  int small = 0;
  len = sizeof small;
  r = sysctl(mib, 2, &small, &len, NULL, 0);
  REC("too short", "r=%d errno=%d len %zu", r, r ? errno : 0, len);
  // Any value so: a number, a string.
  len = 2;
  r = sysctlbyname("kern.maxproc", &small, &len, NULL, 0);
  REC("a number, too short", "r=%d errno=%d len %zu", r, r ? errno : 0, len);
  char s[4];
  len = sizeof s - 1;
  r = sysctlbyname("kern.ostype", s, &len, NULL, 0);
  REC("a string, too short", "r=%d errno=%d len %zu", r, r ? errno : 0, len);
  ABI_END();
  return 0;
}
