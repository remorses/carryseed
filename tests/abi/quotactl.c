// SPDX-License-Identifier: GPL-3.0-or-later

// quotactl: disk quotas, which APFS has none of. Asked on the system's volumes by backup and
// storage tools; what comes back for a quota read, quotas turned on, and a path not there.
#include <errno.h>
#include <string.h>
#include <sys/quota.h>
#include <unistd.h>

#include "abi.h"

int main(void) {
  struct dqblk dq;
  memset(&dq, 0, sizeof dq);
  errno = 0;
  int r = quotactl("/", QCMD(Q_GETQUOTA, USRQUOTA), (int)getuid(), (caddr_t)&dq);
  REC("read a user's quota on /", "r=%d errno=%d", r, r ? errno : 0);
  errno = 0;
  r = quotactl("/", QCMD(Q_QUOTAON, USRQUOTA), 0, (caddr_t)"/.quota.user");
  REC("turn quotas on, /", "r=%d errno=%d", r, r ? errno : 0);
  errno = 0;
  r = quotactl("/abi-quotactl-not-there", QCMD(Q_GETQUOTA, USRQUOTA), 0, (caddr_t)&dq);
  REC("a path not there", "r=%d errno=%d", r, r ? errno : 0);
  ABI_END();
  return 0;
}
