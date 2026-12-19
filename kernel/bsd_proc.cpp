// SPDX-License-Identifier: GPL-3.0-or-later

// proc_info: the queries about this process that libSystem, libdispatch and Foundation
// make about themselves.
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#include <cstdio>
#include <cstring>
#include <ctime>

#include "commpage.h"
#include "darwin.h"
#include "identity.h"
#include "kevent.h"
#include "path.h"
#include "loader.h"
#include "memobj.h"
#include "vm.h"
#include "log.h"
#include "trap.h"
#include "proc.h"
#include "signals.h"

namespace idroid {
extern char g_exe_path[1024];
}

namespace idroid::trap {
int socket_fd_info(const char* dir, int fd, uint8_t* soi);  // bsd_net.cpp
namespace {

namespace d = idroid::darwin;

const char* exe_name(const char* path) {
  const char* s = strrchr(path, '/');
  return s ? s + 1 : path;
}

time_t g_start = time(nullptr);

// Darwin sys/proc_info.h, proc_taskinfo. Linux /proc/PID/stat fields 14,
// 15, 20 and 24 are CPU ticks, thread count and resident pages. Skip comm
// through its last ')' since executable names may contain spaces and ')'.
// What Linux counts of a guest process, in Darwin's units: resident bytes, user and system
// time and the time it started (since the boot) in mach absolute time units, and its threads.
struct Counters {
  uint64_t resident, user, system, start;
  int threads;
};

bool counters_of(int pid, Counters* out) {
  int hp = proc::host_pid_of(pid);
  if (hp <= 0) return false;
  static const long clk_tck = sysconf(_SC_CLK_TCK);
  static const long page_size = sysconf(_SC_PAGESIZE);
  if (clk_tck <= 0 || page_size <= 0) return false;
  char path[64], line[1024];
  snprintf(path, sizeof path, "/proc/%d/stat", hp);
  FILE* file = fopen(path, "re");
  if (!file) return false;
  const char* end = fgets(line, sizeof line, file) ? strrchr(line, ')') : nullptr;
  fclose(file);
  if (!end) return false;
  unsigned long long user = 0, system = 0, start = 0;
  long long pages = 0;
  int threads = 0;
  if (sscanf(end + 1, " %*c %*d %*d %*d %*d %*d %*u %*llu %*llu %*llu %*llu %llu %llu"
                      " %*lld %*lld %*ld %*ld %d %*ld %llu %*llu %lld",
             &user, &system, &threads, &start, &pages) != 5) return false;
  if (pages < 0) pages = 0;
  if (threads < 0) threads = 0;
  const uint64_t hz = static_cast<uint64_t>(clk_tck);
  const uint64_t freq = commpage::frequency();
  *out = {static_cast<uint64_t>(pages) * static_cast<uint64_t>(page_size), user * freq / hz,
          system * freq / hz, start * freq / hz, threads};
  return true;
}

void task_counters(int pid, uint8_t* b) {
  Counters n;
  if (!counters_of(pid, &n)) return;
  uint64_t values[] = {n.resident, n.user, n.system};
  memcpy(b + 8, values, sizeof values);
  memcpy(b + 84, &n.threads, 4);
}

// The host's /proc entry of a guest process ("self" for the caller): false if it has none.
bool proc_dir(int pid, char* out, size_t cap) {
  if (pid == proc::self_pid()) {
    snprintf(out, cap, "/proc/self");
    return true;
  }
  int hp = proc::host_pid_of(pid);
  if (hp <= 0) return false;
  snprintf(out, cap, "/proc/%d", hp);
  return true;
}

// PROC_PIDLISTFDS: struct proc_fdinfo {int32 fd; uint32 kind} for each descriptor below the
// ones ikernel keeps for itself (900 and up), in order. The kind is what /proc says the host
// descriptor is: a kqueue is an eventfd here (kevent.cpp), and so are a PF_SYSTEM event
// socket and necp's descriptor, which only the process itself can tell apart (another's are
// listed as kqueues); a POSIX semaphore or shared memory object is a file in shm_dir.
Sys list_fds(int pid, uint64_t buf, uint64_t cap) {
  char dir[64], link[64], target[512];
  if (!proc_dir(pid, dir, sizeof dir)) return Sys::fail(d::ESRCH_);
  snprintf(link, sizeof link, "%s/fd", dir);
  DIR* dp = opendir(link);
  if (!dp) return Sys::fail(d::ESRCH_);
  std::vector<int> fds;
  while (dirent* e = readdir(dp)) {
    char* end = nullptr;
    long fd = strtol(e->d_name, &end, 10);
    if (end != e->d_name && !*end && fd >= 0 && fd < 900) fds.push_back(static_cast<int>(fd));
  }
  closedir(dp);
  std::sort(fds.begin(), fds.end());
  if (!buf) return Sys::ok((fds.size() + 20) * 8);
  const bool self = pid == proc::self_pid();
  const char* shm = path::shm_dir();
  const size_t shm_len = strlen(shm);
  uint64_t n = 0;
  for (int fd : fds) {
    if (n + 8 > cap) break;
    snprintf(link, sizeof link, "%s/fd/%d", dir, fd);
    ssize_t l = readlink(link, target, sizeof target - 1);
    if (l <= 0) continue;  // closed since (opendir's own, for one)
    target[l] = 0;
    uint32_t kind = 1;  // PROX_FDTYPE_VNODE
    if (!strncmp(target, "socket:", 7)) kind = 2;
    else if (!strncmp(target, "pipe:", 5)) kind = 6;
    else if (!strcmp(target, "anon_inode:[eventfd]")) kind = !self || kevent::is_kqueue_fd(fd) ? 5 : 2;
    else if (!strncmp(target, shm, shm_len) && target[shm_len] == '/')
      kind = strncmp(target + shm_len + 1, "sem-", 4) ? 3 : 4;  // PSHM, PSEM
    else if (!strncmp(target, "anon_inode:", 11)) continue;  // nothing the guest opened
    int32_t rec[2] = {fd, static_cast<int32_t>(kind)};
    memcpy(reinterpret_cast<void*>(buf + n), rec, 8);
    n += 8;
  }
  return Sys::ok(n);
}

// One struct vnode_info_path (1176 bytes) of the file at the guest path `guest`: its
// vinfo_stat as stat() gives it to the guest, its vi_type, and the path. Nothing if it is gone.
void vnode_info_path(const char* guest, uint8_t* b) {
  char host[path::kMax];
  snprintf(host, sizeof host, "%s%s", path::root(), strcmp(guest, "/") ? guest : "");
  struct ::stat st;
  if (::stat(host, &st) != 0) return;
  d::apply_guest_mode(st, host, -1);
  d::stat64_ s;
  d::stat_from_linux(st, &s);
  // vinfo_stat: dev, mode, nlink, ino, uid, gid, then the four times, size, blocks, blksize,
  // flags, gen, rdev.
  memcpy(b + 0, &s.dev, 4);
  memcpy(b + 4, &s.mode, 2);
  memcpy(b + 6, &s.nlink, 2);
  memcpy(b + 8, &s.ino, 8);
  memcpy(b + 16, &s.uid, 4);
  memcpy(b + 20, &s.gid, 4);
  memcpy(b + 24, &s.atime, 64);  // atime, mtime, ctime, birthtime: (sec, nsec) each
  memcpy(b + 88, &s.size, 8);
  memcpy(b + 96, &s.blocks, 8);
  memcpy(b + 104, &s.blksize, 4);
  memcpy(b + 108, &s.flags, 4);
  memcpy(b + 112, &s.gen, 4);
  memcpy(b + 116, &s.rdev, 4);
  // enum vtype: VREG 1, VDIR 2, VBLK 3, VCHR 4, VLNK 5, VSOCK 6, VFIFO 7.
  int32_t vtype = S_ISREG(st.st_mode) ? 1 : S_ISDIR(st.st_mode) ? 2 : S_ISBLK(st.st_mode) ? 3
                : S_ISCHR(st.st_mode) ? 4 : S_ISLNK(st.st_mode) ? 5 : S_ISSOCK(st.st_mode) ? 6 : 7;
  memcpy(b + 136, &vtype, 4);
  memcpy(b + 144, &s.dev, 4);  // vi_fsid: the volume
  snprintf(reinterpret_cast<char*>(b + 152), 1024, "%s", guest);
}

// PROC_PIDVNODEPATHINFO: the working directory, then the root directory, which no process
// here has changed (chroot), so it is all zero as XNU gives it then. Another process's working
// directory is its host process's (path::chdir moves that too).
Sys vnode_path_info(int pid, uint64_t buf, uint64_t cap) {
  constexpr size_t kSize = 2 * 1176;
  if (cap < kSize) return Sys::fail(d::ENOMEM_);
  char cwd[path::kMax] = "/";
  if (pid == proc::self_pid()) {
    snprintf(cwd, sizeof cwd, "%s", path::process_cwd());
  } else {
    char dir[64], link[80], host[path::kMax];
    if (!proc_dir(pid, dir, sizeof dir)) return Sys::fail(d::ESRCH_);
    snprintf(link, sizeof link, "%s/cwd", dir);
    ssize_t l = readlink(link, host, sizeof host - 1);
    if (l <= 0) return Sys::fail(d::ESRCH_);
    host[l] = 0;
    size_t rl = strlen(path::root());
    // One that never moved stands where its host process started, outside the guest's root:
    // the guest's root is where it started too.
    if (!strncmp(host, path::root(), rl) && (host[rl] == '/' || !host[rl]))
      snprintf(cwd, sizeof cwd, "%s", host[rl] ? host + rl : "/");
  }
  static thread_local uint8_t b[kSize];
  memset(b, 0, sizeof b);
  vnode_info_path(cwd, b);
  memcpy(reinterpret_cast<void*>(buf), b, kSize);
  return Sys::ok(kSize);
}

// The /proc maps line of a process for the first mapped region at or above `at` in the guest's
// range (a PROT_NONE reservation counts as unmapped, as for mach_vm_region): its bounds,
// offset, protection, whether shared, and the host file it maps ("" for none).
struct MapsLine {
  uint64_t lo = 0, hi = 0, off = 0;
  int prot = 0;
  bool shared = false;
  char file[path::kMax] = {};
};

bool maps_line(const char* dir, uint64_t at, MapsLine* out) {
  char p[80];
  snprintf(p, sizeof p, "%s/maps", dir);
  FILE* f = fopen(p, "re");
  if (!f) return false;
  static thread_local char line[path::kMax + 256];
  bool found = false;
  const uint64_t glo = vm::kGuestLo, ghi = vm::guest_hi();
  while (fgets(line, sizeof line, f)) {
    unsigned long long lo, hi, off;
    char perm[8];
    int name = 0;
    if (sscanf(line, "%llx-%llx %7s %llx %*s %*s %n", &lo, &hi, perm, &off, &name) < 4) continue;
    if (hi <= at || hi <= glo || lo >= ghi || !strncmp(perm, "---", 3)) continue;
    out->lo = lo < glo ? glo : lo;
    out->hi = hi;
    out->off = off;
    out->prot = (perm[0] == 'r' ? 1 : 0) | (perm[1] == 'w' ? 2 : 0) | (perm[2] == 'x' ? 4 : 0);
    out->shared = perm[3] == 's';
    if (name > 0 && line[name] == '/') {
      snprintf(out->file, sizeof out->file, "%s", line + name);
      out->file[strcspn(out->file, "\n")] = 0;
    }
    found = true;
    break;
  }
  fclose(f);
  return found;
}

// PROC_PIDREGIONPATHINFO (arg: an address): struct proc_regionwithpathinfo, a proc_regioninfo of
// the first region at or above the address and the vnode_info_path of the file it maps. The
// shared cache is a submap of its own on XNU, which names no file: its regions name none here.
Sys region_path_info(int pid, uint64_t at, uint64_t buf, uint64_t cap) {
  constexpr size_t kSize = 96 + 1176;
  if (cap < kSize) return Sys::fail(d::ENOMEM_);
  char dir[64];
  if (!proc_dir(pid, dir, sizeof dir)) return Sys::fail(d::ESRCH_);
  MapsLine m;
  if (pid == proc::self_pid()) {
    // This process's regions as mach_vm_region gives them; the file from the maps.
    memobj::Region r;
    if (!memobj::region(at, &r)) return Sys::fail(d::EINVAL_);
    MapsLine named;
    if (maps_line(dir, r.lo, &named) && named.lo <= r.lo) snprintf(m.file, sizeof m.file, "%s", named.file);
    m.lo = r.lo;
    m.hi = r.hi;
    m.off = r.offset;
    m.prot = r.prot;
    m.shared = r.shared;
  } else if (!maps_line(dir, at, &m)) {
    return Sys::fail(d::EINVAL_);
  }
  static thread_local uint8_t b[kSize];
  memset(b, 0, sizeof b);
  const bool cache = loader::g_cache.base && m.lo >= loader::g_cache.base &&
                     m.lo < loader::g_cache.base + loader::g_cache.size;
  const size_t rl = strlen(path::root());
  const bool guest_file = !cache && m.file[0] && !strncmp(m.file, path::root(), rl) && m.file[rl] == '/';
  // pri_protection, pri_max_protection (VM_PROT_ALL), pri_inheritance (VM_INHERIT_SHARE 0 /
  // COPY 1), pri_flags (PROC_REGION_SHARED 2), pri_offset, then pri_share_mode (SM_COW 1 for a
  // file's private pages, SM_PRIVATE 2, SM_SHARED 4), pri_address, pri_size.
  uint32_t head[4] = {static_cast<uint32_t>(m.prot), 7, m.shared ? 0u : 1u, m.shared ? 2u : 0u};
  memcpy(b, head, 16);
  memcpy(b + 16, &m.off, 8);
  uint32_t share = m.shared ? 4 : m.file[0] ? 1 : 2;
  memcpy(b + 60, &share, 4);
  uint64_t size = m.hi - m.lo;
  memcpy(b + 80, &m.lo, 8);
  memcpy(b + 88, &size, 8);
  if (guest_file) {
    char* deleted = strstr(m.file, " (deleted)");
    if (!deleted) vnode_info_path(m.file + rl, b + 96);
  }
  memcpy(reinterpret_cast<void*>(buf), b, kSize);
  return Sys::ok(kSize);
}

Sys copy_out(uint64_t buf, uint64_t cap, const void* src, size_t len) {
  if (cap < len) return Sys::fail(d::ENOMEM_);
  memcpy(reinterpret_cast<void*>(buf), src, len);
  return Sys::ok(len);
}

// struct proc_fileinfo (24 bytes) of descriptor `fd` of the process whose /proc entry is `dir`,
// from its fdinfo there: the open flags as XNU's file flags (FREAD 1, FWRITE 2, FNONBLOCK 4,
// FAPPEND 8), its status (PROC_FP_CLEXEC 2), its offset, and the type given.
void proc_fileinfo(const char* dir, int fd, int32_t type, uint8_t* b) {
  char path[96], text[512];
  snprintf(path, sizeof path, "%s/fdinfo/%d", dir, fd);
  FILE* f = fopen(path, "re");
  if (!f) return;
  long long pos = 0;
  unsigned flags = 0;
  while (fgets(text, sizeof text, f)) {
    sscanf(text, "pos: %lld", &pos);
    sscanf(text, "flags: %o", &flags);
  }
  fclose(f);
  const unsigned acc = flags & O_ACCMODE;
  uint32_t open_flags = (acc == O_RDONLY ? 1 : acc == O_WRONLY ? 2 : 3) | (flags & O_NONBLOCK ? 4 : 0) |
                        (flags & O_APPEND ? 8 : 0);
  uint32_t status = flags & O_CLOEXEC ? 2 : 0;
  int64_t offset = pos;
  memcpy(b + 0, &open_flags, 4);
  memcpy(b + 4, &status, 4);
  memcpy(b + 8, &offset, 8);
  memcpy(b + 16, &type, 4);
}

// proc_pidfdinfo(pid, fd, flavor): a file's PROC_PIDFDVNODEINFO (proc_fileinfo and vnode_info,
// 176 bytes) or PROC_PIDFDVNODEPATHINFO (with the path, 1200), a socket's PROC_PIDFDSOCKETINFO
// (proc_fileinfo and socket_info, 792). A descriptor of another kind than asked is EBADF, as
// XNU's, but a socket asked of what is none is ENOTSOCK.
Sys fd_info(int pid, int fd, int flavor, uint64_t buf, uint64_t cap) {
  if (flavor < 1 || flavor > 10) return Sys::fail(d::EINVAL_);
  if (flavor != 1 && flavor != 2 && flavor != 3) {
    ILOG(kMissing, "proc_pidfdinfo flavor %d", flavor);
    return Sys::fail(d::ENOTSUP_);
  }
  char dir[64], link[96], target[path::kMax];
  if (!proc_dir(pid, dir, sizeof dir)) return Sys::fail(d::ESRCH_);
  if (fd < 0 || fd >= 900) return Sys::fail(d::EBADF_);  // ikernel's own
  static thread_local uint8_t b[1200];
  memset(b, 0, sizeof b);
  if (flavor == 3) {
    if (cap < 792) return Sys::fail(d::ENOMEM_);
    if (int e = socket_fd_info(dir, fd, b + 24)) return Sys::fail(e);
    proc_fileinfo(dir, fd, 2 /*DTYPE_SOCKET*/, b);
    return copy_out(buf, cap, b, 792);
  }
  const size_t size = flavor == 1 ? 176 : 1200;
  if (cap < size) return Sys::fail(d::ENOMEM_);
  snprintf(link, sizeof link, "%s/fd/%d", dir, fd);
  ssize_t l = readlink(link, target, sizeof target - 1);
  if (l <= 0) return Sys::fail(d::EBADF_);
  target[l] = 0;
  // A file under the guest's root, or a device node (path::resolve leaves /dev as it is).
  const char* root = path::root();
  const size_t rl = strlen(root);
  const char* guest = nullptr;
  if (!strncmp(target, root, rl) && (target[rl] == '/' || !target[rl])) guest = target[rl] ? target + rl : "/";
  else if (!strncmp(target, "/dev/", 5)) guest = target;
  if (!guest) return Sys::fail(d::EBADF_);
  proc_fileinfo(dir, fd, 1 /*DTYPE_VNODE*/, b);
  vnode_info_path(guest, b + 24);
  if (flavor == 1) memset(b + 24 + 152, 0, sizeof b - 24 - 152);  // vnode_info: no path
  else snprintf(reinterpret_cast<char*>(b + 24 + 152), 1024, "%s", guest);
  return copy_out(buf, cap, b, size);
}

}  // namespace

// proc_info_extended_id(callnum, pid, flavor, flags, ext_id, arg, buffer, buffersize): the
// same queries, answered only if the pid still names the process the caller means
// (PIF_COMPARE_IDVERSION 1: ext_id is its idversion; PIF_COMPARE_UNIQUEID 2: its unique
// id). Here every process has idversion 1 and its pid as unique id.
Sys proc_info(Ctx&, const uint64_t* a);
Sys proc_info_extended_id(Ctx& c, const uint64_t* a) {
  uint32_t flags = static_cast<uint32_t>(a[3]);
  if ((flags & 3) == 3) return Sys::fail(d::EINVAL_);
  if (static_cast<int>(a[0]) == 2) {
    int32_t pid = static_cast<int32_t>(a[1]) ? static_cast<int32_t>(a[1]) : proc::self_pid();
    if (((flags & 1) && a[4] != 1) || ((flags & 2) && a[4] != static_cast<uint64_t>(pid))) return Sys::fail(d::ESRCH_);
  }
  const uint64_t b[6] = {a[0], a[1], a[2], a[5], a[6], a[7]};
  return proc_info(c, b);
}

// proc_info(callnum, pid, flavor, arg, buffer, buffersize)
Sys proc_info(Ctx& c, const uint64_t* a) {
  int call = static_cast<int>(a[0]);
  int pid = static_cast<int>(a[1]);
  int flavor = static_cast<int>(a[2]);
  uint64_t buf = a[4], cap = a[5];
  int self = proc::self_pid();
  int32_t target_ppid = 0;
  char target_path[512] = {};
  if (call == 2) {
    // Any process in the table: answers are about it (`self` below means the target).
    int32_t t = pid ? pid : self;
    if (!proc::path_of(t, target_path, sizeof target_path)) return Sys::fail(d::ESRCH_);
    target_ppid = proc::ppid_of(t);
    self = t;
    pid = t;
  }
  switch (call) {
    case 1: {  // LISTPIDS
      // proc_listpids passes the selection type in the pid argument.
      // Keep non-root iOS callers restricted to themselves, matching iOS sandboxing.
      if (pid == 1 && (!identity::ios() || proc::cred().euid == 0)) {  // PROC_ALL_PIDS
        int32_t pids[proc::kMaxProcs];
        int count = proc::guest_pids(pids);
        if (!buf) return Sys::ok((count + 20) * sizeof(int32_t));
        int32_t bufsize = static_cast<int32_t>(cap);
        if (bufsize < static_cast<int32_t>(sizeof(int32_t))) return Sys::fail(d::ENOMEM_);
        uint32_t max_pids = static_cast<uint32_t>(bufsize) / sizeof(int32_t);
        if (max_pids < static_cast<uint32_t>(count)) count = static_cast<int>(max_pids);
        size_t bytes = static_cast<size_t>(count) * sizeof(int32_t);
        if (!idroid::trap::copy_out(buf, pids, bytes)) return Sys::fail(d::EFAULT_);
        return Sys::ok(bytes);
      }
      if (!buf) return Sys::ok(4 * 64);
      int32_t bufsize = static_cast<int32_t>(cap);
      if (bufsize < static_cast<int32_t>(sizeof(int32_t))) return Sys::fail(d::ENOMEM_);
      int32_t p = self;
      if (!idroid::trap::copy_out(buf, &p, sizeof p)) return Sys::fail(d::EFAULT_);
      return Sys::ok(sizeof p);
    }
    case 2: {  // PIDINFO
      if (pid != self && pid != 0) return Sys::fail(d::ESRCH_);
      proc::Cred cr{};
      proc::cred_of_pid(pid, &cr);  // the target's ids
      // struct proc_bsdinfo (136 bytes) and struct proc_taskinfo (96 bytes), as XNU lays them
      // out; PROC_PIDTASKALLINFO is the one followed by the other.
      auto bsdinfo = [&](uint8_t* b) {
        uint32_t v[12] = {0x10 /*LP64*/, 2 /*SRUN*/, 0, static_cast<uint32_t>(self),
                          static_cast<uint32_t>(target_ppid), cr.euid, cr.egid, cr.ruid, cr.rgid, cr.svuid,
                          cr.svgid};
        memcpy(b, v, 48);
        strncpy(reinterpret_cast<char*>(b + 48), exe_name(target_path), 16);
        strncpy(reinterpret_cast<char*>(b + 64), exe_name(target_path), 32);
        uint32_t pgid = static_cast<uint32_t>(self);
        memcpy(b + 100, &pgid, 4);
        uint64_t start = static_cast<uint64_t>(g_start);
        memcpy(b + 120, &start, 8);
      };
      auto taskinfo = [pid](uint8_t* b) {
        uint64_t vsz = 1ull << 32, rsz = 64ull << 20;
        memcpy(b, &vsz, 8);
        memcpy(b + 8, &rsz, 8);
        task_counters(pid, b);
      };
      switch (flavor) {
        case 2: {  // PROC_PIDTASKALLINFO: proc_bsdinfo, then proc_taskinfo
          uint8_t b[136 + 96] = {};
          bsdinfo(b);
          taskinfo(b + 136);
          return copy_out(buf, cap, b, sizeof b);
        }
        case 3: {  // PROC_PIDTBSDINFO
          uint8_t b[136] = {};
          bsdinfo(b);
          return copy_out(buf, cap, b, sizeof b);
        }
        case 13: {  // PROC_PIDT_SHORTBSDINFO
          uint8_t b[64] = {};
          uint32_t v[4] = {static_cast<uint32_t>(self), static_cast<uint32_t>(target_ppid),
                           static_cast<uint32_t>(self), 2};
          memcpy(b, v, 16);
          strncpy(reinterpret_cast<char*>(b + 16), exe_name(target_path), 16);
          uint32_t tail[7] = {0x10 /*LP64*/, cr.euid, cr.egid, cr.ruid, cr.rgid, cr.svuid, cr.svgid};
          memcpy(b + 32, tail, sizeof tail);
          return copy_out(buf, cap, b, sizeof b);
        }
        case 11: {  // PROC_PIDPATHINFO: copies the NUL-terminated path and returns 0
          size_t len = strlen(target_path) + 1;
          if (cap < len) return Sys::fail(d::ENOMEM_);
          memcpy(reinterpret_cast<void*>(buf), target_path, len);
          return Sys::ok(0);
        }
        case 18: {  // PROC_PIDT_BSDINFOWITHUNIQID: proc_bsdinfo + proc_uniqidentifierinfo
          uint8_t b[192] = {};
          bsdinfo(b);
          uint64_t uniq = static_cast<uint64_t>(self);
          uint64_t parent = target_ppid > 0 ? static_cast<uint64_t>(target_ppid) : 0;
          int32_t version = 1;
          memcpy(b + 136 + 16, &uniq, 8);
          memcpy(b + 136 + 24, &parent, 8);
          memcpy(b + 136 + 32, &version, 4);
          return copy_out(buf, cap, b, sizeof b);
        }
        case 17: {  // PROC_PIDUNIQIDENTIFIERINFO: uuid, uniqueid, puniqueid, idversion
          uint8_t b[56] = {};
          uint64_t uniq = static_cast<uint64_t>(self);
          uint64_t puniq = target_ppid > 0 ? static_cast<uint64_t>(target_ppid) : 0;
          memcpy(b + 16, &uniq, 8);
          memcpy(b + 24, &puniq, 8);
          int32_t idv = 1;
          memcpy(b + 32, &idv, 4);
          return copy_out(buf, cap, b, sizeof b);
        }
        case 4: {  // PROC_PIDTASKINFO
          uint8_t b[96] = {};
          taskinfo(b);
          return copy_out(buf, cap, b, sizeof b);
        }
        case 1:  // PROC_PIDLISTFDS
          return list_fds(pid, buf, cap);
        case 6:     // PROC_PIDLISTTHREADS: each thread's handle
        case 28: {  // PROC_PIDLISTTHREADIDS: each thread's id
          // As many as fit, whole; with no buffer, room for them all.
          const int hp = pid == proc::self_pid() ? 0 : proc::host_pid_of(pid);
          if (pid != proc::self_pid() && hp <= 0) return Sys::fail(d::ESRCH_);
          static thread_local uint64_t list[1024];
          uint32_t n = idroid::thread_list(hp, list, 1024, flavor == 28);
          if (n > 1024) n = 1024;
          if (!buf) return Sys::ok((n + 20) * 8ull);
          uint64_t fit = std::min<uint64_t>(n, cap / 8);
          if (fit && !idroid::trap::copy_out(buf, list, fit * 8)) return Sys::fail(d::EFAULT_);
          return Sys::ok(fit * 8);
        }
        case 5:     // PROC_PIDTHREADINFO: struct proc_threadinfo of a thread by its handle
        case 15: {  // PROC_PIDTHREADID64INFO: the same by its id
          if (cap < 112) return Sys::fail(d::ENOMEM_);
          const int hp = pid == proc::self_pid() ? 0 : proc::host_pid_of(pid);
          if (pid != proc::self_pid() && hp <= 0) return Sys::fail(d::ESRCH_);
          uint8_t b[112];
          if (!idroid::thread_list_info(hp, exe_name(target_path), a[3], flavor == 15, b)) return Sys::fail(d::ESRCH_);
          return copy_out(buf, cap, b, sizeof b);
        }
        case 8:  // PROC_PIDREGIONPATHINFO
          return region_path_info(pid, a[3], buf, cap);
        case 9:  // PROC_PIDVNODEPATHINFO
          return vnode_path_info(pid, buf, cap);
        case 30: {  // PROC_PIDPLATFORMINFO: the platform the binary was built for
          uint32_t platform = loader::g_platform;
          return copy_out(buf, cap, &platform, 4);
        }
        case 20: {  // PROC_PIDCOALITIONINFO: resource and jetsam coalition ids, then reserved
          uint64_t b[5] = {1, 2, 0, 0, 0};
          return copy_out(buf, cap, b, sizeof b);
        }
        default:
          if (flavor == 24 || flavor == 25) return Sys::fail(d::ESRCH_);  // no exit reason yet
          ILOG(kMissing, "proc_info pidinfo flavor %d", flavor);
          return Sys::fail(d::ENOTSUP_);
      }
    }
    case 9: {  // PIDRUSAGE (proc_pid_rusage): rusage_info_v0..v6
      // Zero but for what every version begins with (sys/resource.h, rusage_info_v0) and
      // Linux counts: the times, the resident size (the footprint too: Linux has no such
      // number) and when the process started. A process viewer leaves out one with none.
      static const uint32_t kSizes[7] = {96, 144, 160, 248, 296, 304, 464};
      if (flavor < 0 || flavor > 6) return Sys::fail(d::EINVAL_);
      if (!proc::path_of(pid, nullptr, 0)) return Sys::fail(d::ESRCH_);
      uint8_t b[464] = {};
      Counters n;
      if (counters_of(pid, &n)) {
        const uint64_t v[] = {n.user, n.system};  // ri_user_time, ri_system_time
        memcpy(b + 16, v, sizeof v);
        memcpy(b + 64, &n.resident, 8);  // ri_resident_size
        memcpy(b + 72, &n.resident, 8);  // ri_phys_footprint
        memcpy(b + 80, &n.start, 8);     // ri_proc_start_abstime
      }
      if (!idroid::trap::copy_out(buf, b, kSizes[flavor])) return Sys::fail(d::EFAULT_);
      return Sys::ok();
    }
    case 7: {  // TERMINATE (libproc's proc_terminate): how launchd stops its jobs at shutdown
      // A superuser asks; a process cannot end itself this way. The answer is the signal
      // sent: XNU sends SIGKILL to a process that tracks its dirty state and is clean, else
      // SIGTERM; ikernel tracks none (DIRTYCONTROL below), so SIGTERM.
      proc::Cred me{};
      if (pid <= 0) return Sys::fail(d::EINVAL_);
      if (pid == self) return Sys::fail(d::EPERM_);
      if (!proc::path_of(pid, nullptr, 0)) return Sys::fail(d::ESRCH_);
      if (!proc::cred_of_pid(self, &me) || me.euid != 0) return Sys::fail(d::EPERM_);
      const uint64_t k[3] = {static_cast<uint64_t>(pid), 15 /*SIGTERM*/, 1};
      Sys r = proc::kill(c, k);
      if (r.err) return r;
      return Sys::ok(15);
    }
    case 3:  // PIDFDINFO (proc_pidfdinfo: pid, fd in the arg, flavor)
      if (!proc::path_of(pid ? pid : self, nullptr, 0)) return Sys::fail(d::ESRCH_);
      return fd_info(pid ? pid : self, static_cast<int>(a[3]), flavor, buf, cap);
    case 0xf:  // SET_DYLD_IMAGES (proc_set_dyld_images): the caller's own dyld_all_image_infos
      if (pid != self) return Sys::fail(d::EINVAL_);
      proc::set_dyld_info(buf, static_cast<uint32_t>(cap));
      return Sys::ok();
    case 5:   // SETCONTROL
      // PROC_SELFSET_THREADNAME (pthread_setname_np): the calling thread's name, for thread_info.
      if (flavor == 2 && pid == self) {
        char name[64] = {};
        size_t len = cap < sizeof name - 1 ? static_cast<size_t>(cap) : sizeof name - 1;
        if (len && !idroid::trap::copy_in(name, buf, len)) return Sys::fail(d::EFAULT_);
        idroid::thread_set_name(name, strnlen(name, len));
      }
      return Sys::ok();
    case 8:   // DIRTYCONTROL
    case 0xe: // UDATA_INFO
      return Sys::ok();
    default:
      ILOG(kMissing, "proc_info call %d flavor %d", call, flavor);
      return Sys::fail(d::ENOTSUP_);
  }
}

}  // namespace idroid::trap
