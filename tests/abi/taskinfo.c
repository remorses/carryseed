// SPDX-License-Identifier: GPL-3.0-or-later

// Mach task_info's records of how much a task has used: TASK_THREAD_TIMES_INFO (its live
// threads' CPU time), TASK_BASIC_INFO_64_2 and MACH_TASK_BASIC_INFO (sizes and times) and
// TASK_VM_INFO (memory, with the footprint jetsam judges a process by). Memory monitors, the
// frameworks that check their own footprint and process viewers read them. Recorded: the
// counts, which buffers are refused, and relations (it grows when memory is touched, the
// times move when the CPU is used), not the numbers.
#include <mach/mach.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "abi.h"

#pragma pack(push, 4)
struct basic_64_2 {  // TASK_BASIC_INFO_64_2 (18): task_basic_info_64 on arm64
  integer_t suspend_count;
  mach_vm_size_t virtual_size, resident_size;
  time_value_t user_time, system_time;
  policy_t policy;
};
#pragma pack(pop)

static uint64_t us(time_value_t t) { return (uint64_t)t.seconds * 1000000 + (uint64_t)t.microseconds; }

static struct task_vm_info vm(kern_return_t* kr, mach_msg_type_number_t* n) {
  struct task_vm_info v;
  memset(&v, 0, sizeof v);
  *n = TASK_VM_INFO_COUNT;
  *kr = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&v, n);
  return v;
}

int main(void) {
  task_t t = mach_task_self();
  kern_return_t kr;
  mach_msg_type_number_t n;

  struct task_thread_times_info tt0, tt1;
  n = TASK_THREAD_TIMES_INFO_COUNT;
  kr = task_info(t, TASK_THREAD_TIMES_INFO, (task_info_t)&tt0, &n);
  REC("thread times", "kr %d count %u", kr, n);
  for (volatile long i = 0; i < 200000000; ++i) {}
  n = TASK_THREAD_TIMES_INFO_COUNT;
  task_info(t, TASK_THREAD_TIMES_INFO, (task_info_t)&tt1, &n);
  REC("thread times, user, after a loop", "%s", us(tt1.user_time) > us(tt0.user_time) ? "grew" : "did not grow");

  struct basic_64_2 b2;
  memset(&b2, 0, sizeof b2);
  n = sizeof b2 / 4;
  kr = task_info(t, 18, (task_info_t)&b2, &n);
  REC("basic 64_2", "kr %d count %u", kr, n);
  REC("basic 64_2 sizes", "resident %s, virtual %s, suspended %d, policy %d", b2.resident_size ? "some" : "none",
      b2.virtual_size >= b2.resident_size ? "at least as much" : "less", b2.suspend_count, b2.policy);
  REC("basic 64_2 times", "%s", us(b2.user_time) ? "some" : "none");

  struct mach_task_basic_info mb;
  memset(&mb, 0, sizeof mb);
  n = MACH_TASK_BASIC_INFO_COUNT;
  kr = task_info(t, MACH_TASK_BASIC_INFO, (task_info_t)&mb, &n);
  REC("mach basic", "kr %d count %u", kr, n);
  REC("mach basic sizes", "resident %s, virtual %s, peak %s, suspended %d, policy %d", mb.resident_size ? "some" : "none",
      mb.virtual_size >= mb.resident_size ? "at least as much" : "less",
      mb.resident_size_max >= mb.resident_size ? "at least as much" : "less", mb.suspend_count, mb.policy);

  struct task_vm_info v0 = vm(&kr, &n);
  REC("vm", "kr %d count %s", kr, n == TASK_VM_INFO_COUNT ? "all of it" : "other");
  REC("vm page size", "%s", v0.page_size == (int)vm_page_size ? "the page size" : "other");
  REC("vm sizes", "resident %s, virtual %s, footprint %s, regions %s", v0.resident_size ? "some" : "none",
      v0.virtual_size >= v0.resident_size ? "at least as much" : "less", v0.phys_footprint ? "some" : "none",
      v0.region_count > 0 ? "some" : "none");
  REC("vm addresses", "%s", v0.min_address && v0.max_address > v0.min_address ? "a range" : "none");

  // 64 MB touched: resident memory, the footprint and the anonymous ("internal") part grow.
  size_t len = 64ull << 20;
  char* p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  for (size_t i = 0; i < len; i += 4096) p[i] = 1;
  struct task_vm_info v1 = vm(&kr, &n);
  uint64_t mb32 = 32ull << 20;
  REC("vm after 64 MB", "resident %s, footprint %s, internal %s",
      v1.resident_size >= v0.resident_size + mb32 ? "grew" : "did not grow",
      v1.phys_footprint >= v0.phys_footprint + mb32 ? "grew" : "did not grow",
      v1.internal >= v0.internal + mb32 ? "grew" : "did not grow");
  REC("vm peak", "%s", v1.resident_size_peak >= v1.resident_size ? "at least the resident size" : "less");
  munmap(p, len);

  // Shorter buffers: an older revision's count is answered with that revision; shorter than
  // the first is refused.
  struct task_vm_info v2;
  n = TASK_VM_INFO_REV1_COUNT;
  kr = task_info(t, TASK_VM_INFO, (task_info_t)&v2, &n);
  REC("vm, rev1's count", "kr %d count %s", kr, n == TASK_VM_INFO_REV1_COUNT ? "rev1's" : "other");
  n = TASK_VM_INFO_REV0_COUNT - 1;
  REC("vm, short of rev0", "kr %d", task_info(t, TASK_VM_INFO, (task_info_t)&v2, &n));
  n = TASK_THREAD_TIMES_INFO_COUNT - 1;
  REC("thread times, one short", "kr %d", task_info(t, TASK_THREAD_TIMES_INFO, (task_info_t)&tt0, &n));
  n = MACH_TASK_BASIC_INFO_COUNT - 1;
  REC("mach basic, one short", "kr %d", task_info(t, MACH_TASK_BASIC_INFO, (task_info_t)&mb, &n));

  ABI_END();
  return 0;
}
