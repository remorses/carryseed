// SPDX-License-Identifier: GPL-3.0-or-later

// Crash reports. On a phone, a process that dies of a fault or an abort leaves a corpse, and
// the daemon ReportCrash turns it into a report, a file NAME-DATE.ips in
// /private/var/mobile/Library/Logs/CrashReporter, which Settings, Xcode and the apps that list
// crashes read. ikernel keeps no corpses and delivers no Mach exceptions, so ReportCrash never
// hears of a crash here. Until it does, ikernel writes the report itself, in the dying
// process: this file is a deliberate stand-in for ReportCrash, to be taken out once corpses
// exist.
//
// The format: two JSON objects, a header on the first line and the body after it. The field
// names are those of Apple's public documentation, "Interpreting the JSON format of a crash
// report" (developer.apple.com/documentation/xcode/interpreting-the-json-format-of-a-crash-report);
// nothing here is taken from ReportCrash or from Apple's sources. What this cannot know is left
// out or empty (bundle and version information, thread names and queues, the VM summary).
//
// Layouts read from the guest's memory, each from a public header:
//   - Mach-O headers and load commands: <mach-o/loader.h> (see crashreport_format.h).
//   - The shared cache's image table: dyld's dyld_cache_format.h. Of dyld_cache_header, the
//     words imagesOffset and imagesCount at 0x1C0 and 0x1C4 (in caches older than the split
//     ones, at 0x18 and 0x1C); of dyld_cache_image_info, 32 bytes an image: address (u64),
//     modTime (u64), inode (u64), pathFileOffset (u32), pad (u32).
//   - __crash_info sections (crashreporter_annotations_t: a version word, then the pointers
//     message, signature, backtrace, message2): CrashReporterClient.h as published with
//     Apple's open sources and used by LLVM and Swift.
//
// It runs in a signal handler, in a process whose heap may be ruined: nothing here allocates,
// takes a lock guest code could hold, or waits without a limit. All of the guest's memory is
// read through process_vm_readv, which fails where a pointer is bad instead of faulting. The
// state is static: one report a process (g_state). Whatever fails, the report is given up with
// one log line and the process ends as it would have.
#include "crashreport.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <initializer_list>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "commpage.h"
#include "crashreport_format.h"
#include "darwin.h"
#include "identity.h"
#include "loader.h"
#include "log.h"
#include "path.h"
#include "proc.h"
#include "signals.h"
#include "trap.h"
#include "vm.h"

namespace idroid {
extern char g_exe_path[1024];
}

namespace idroid::crashreport {
namespace {

constexpr char kDir[] = "/private/var/mobile/Library/Logs/CrashReporter";
constexpr char kDirParent[] = "/private/var/mobile/Library/Logs";
constexpr uint32_t kMobile = 501;  // the owner of the reports: mobile's uid and gid
constexpr uint64_t kAddressBits = 0x0000007FFFFFFFFFull;  // without pointer-authentication bits
constexpr uint32_t kMaxThreads = 256, kMaxFrames = 512, kMaxFramePool = 65536;
constexpr uint32_t kMaxImages = 4096, kMaxFileImages = 1024, kMaxCacheImages = 8192;
constexpr uint16_t kNoImage = 0xffff;
// A program that crashes over and over must not fill the disk: no more than kRecentMax reports
// of one name within kRecentSeconds.
constexpr int kRecentMax = 5, kRecentSeconds = 60;
constexpr int kStopThreadsMs = 200;

// 0: no report yet, 1: being written, 2: written or given up.
std::atomic<int> g_state{0};

// ---- The guest's memory -------------------------------------------------------------------------

bool read_guest(uint64_t addr, void* out, size_t n) {
  if (!vm::range_in_guest(addr, n)) return false;
  iovec local = {out, n}, remote = {reinterpret_cast<void*>(addr), n};
  return process_vm_readv(static_cast<pid_t>(syscall(SYS_getpid)), &local, 1, &remote, 1, 0) ==
         static_cast<ssize_t>(n);
}

// A C string of the guest's, as far as it can be read: up to cap - 1 bytes. Returns its length.
size_t read_guest_string(uint64_t addr, char* out, size_t cap) {
  size_t n = 0;
  while (n + 1 < cap) {
    // To the end of the page, so that a string that ends before unmapped memory is read.
    size_t want = cap - 1 - n;
    const size_t in_page = vm::kPage - (addr + n) % vm::kPage;
    if (want > in_page) want = in_page;
    if (!read_guest(addr + n, out + n, want)) break;
    if (void* nul = memchr(out + n, 0, want)) {
      n = static_cast<size_t>(static_cast<char*>(nul) - out);
      break;
    }
    n += want;
  }
  out[n] = 0;
  return n;
}

// ---- Images -------------------------------------------------------------------------------------

struct Image {
  uint64_t base, size;  // where its header is, and its __TEXT segment's size
  uint8_t uuid[16];
  uint32_t path;        // in g_names (0: none)
  bool arm64e;
};
Image g_images[kMaxImages];
uint32_t g_nimages = 0, g_nfile_images = 0;
int g_main_image = -1;  // the MH_EXECUTE among them

char g_names[1 << 18] = {};
uint32_t g_names_len = 1;  // (offset 0 is the empty name)

uint32_t keep_name(const char* s) {
  const size_t n = strlen(s) + 1;
  if (n > sizeof g_names - g_names_len) return 0;
  memcpy(g_names + g_names_len, s, n);
  g_names_len += static_cast<uint32_t>(n);
  return g_names_len - static_cast<uint32_t>(n);
}

const char* base_name(const char* path) {
  const char* slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

uint8_t g_cmds[1 << 16];  // an image's load commands, as many as fit

// The header and load commands at addr in the guest, as a Mach-O image's.
bool facts_at(uint64_t addr, ImageFacts* out) {
  uint8_t header[macho::kHeaderSize];
  if (!read_guest(addr, header, sizeof header)) return false;
  const macho::Header h = macho::parse_header(header);
  if (h.magic != macho::kMagic64) return false;
  uint32_t len = h.sizeofcmds < sizeof g_cmds ? h.sizeofcmds : static_cast<uint32_t>(sizeof g_cmds);
  // Where the whole table cannot be read, what the first page holds of it.
  if (!read_guest(addr + sizeof header, g_cmds, len)) {
    const uint32_t first = static_cast<uint32_t>(vm::kPage - addr % vm::kPage) - macho::kHeaderSize;
    if (first >= len || !read_guest(addr + sizeof header, g_cmds, first)) return false;
    len = first;
  }
  return image_facts(header, g_cmds, len, out);
}

int add_image(uint64_t base, const ImageFacts& f, const char* path) {
  if (g_nimages == kMaxImages) return -1;
  Image& im = g_images[g_nimages];
  im.base = base;
  im.size = f.has_text ? f.text_vmsize : 0;
  memcpy(im.uuid, f.uuid, 16);
  im.path = keep_name(path);
  im.arm64e = f.arm64e;
  return static_cast<int>(g_nimages++);
}

bool in_cache(uint64_t a) {
  const auto& c = loader::g_cache;
  return c.base && a >= c.base && a - c.base < c.size;
}

uint64_t parse_hex(const char*& p) {
  uint64_t v = 0;
  for (;; ++p) {
    if (*p >= '0' && *p <= '9') v = v << 4 | static_cast<uint64_t>(*p - '0');
    else if (*p >= 'a' && *p <= 'f') v = v << 4 | static_cast<uint64_t>(*p - 'a' + 10);
    else return v;
  }
}

// One line of /proc/self/maps, "LO-HI PERM OFFSET DEV INODE PATH": a mapping of a file that
// begins with a Mach-O header is an image dyld or the loader mapped (the executable, an app's
// frameworks, tweaks). The images of the shared cache are found in the cache's own table.
void maps_line(char* line) {
  const char* p = line;
  const uint64_t lo = parse_hex(p);
  if (*p != '-' || !vm::in_guest(lo) || in_cache(lo)) return;
  ++p;
  parse_hex(p);
  if (p[0] != ' ' || p[1] != 'r') return;
  char* path = strchr(line, '/');
  if (!path || g_nfile_images == kMaxFileImages) return;
  if (g_nimages && g_images[g_nimages - 1].base == lo) return;
  ImageFacts f;
  if (!facts_at(lo, &f)) return;
  if (f.filetype != 2 && f.filetype != 6 && f.filetype != 7 && f.filetype != 8) return;
  // The host's path back to the guest's: the root's prefix off, and what Linux adds to the
  // name of a file that was unlinked since.
  size_t n = strlen(path);
  static constexpr char kDeleted[] = " (deleted)";
  if (n > sizeof kDeleted - 1 && !strcmp(path + n - (sizeof kDeleted - 1), kDeleted)) path[n - (sizeof kDeleted - 1)] = 0;
  const size_t root = path::root_len();
  if (root > 1 && !strncmp(path, path::root(), root) && path[root] == '/') path += root;
  else if (f.filetype == 2) path = g_exe_path;  // (a root reached under another name)
  const int at = add_image(lo, f, path);
  if (at < 0) return;
  ++g_nfile_images;
  if (f.filetype == 2 && g_main_image < 0) g_main_image = at;
}

void collect_file_images() {
  int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  static char buf[1 << 14];
  static char line[1280];
  size_t len = 0;
  bool overlong = false;
  uint32_t lines = 0;
  for (ssize_t n; lines < 200000 && (n = read(fd, buf, sizeof buf)) > 0;) {
    for (ssize_t i = 0; i < n; ++i) {
      if (buf[i] != '\n') {
        if (len + 1 < sizeof line) line[len++] = buf[i];
        else overlong = true;
        continue;
      }
      line[len] = 0;
      if (!overlong) maps_line(line);
      len = 0;
      overlong = false;
      ++lines;
    }
  }
  close(fd);
}

// The shared cache's image table: where each image's header is and where its path is.
struct CacheImage {
  uint64_t addr;
  uint32_t path;    // from the cache's base; kDyldPath: dyld itself
  uint16_t image;   // its place in g_images + 1 once a frame was found in it, else 0
};
constexpr uint32_t kDyldPath = 0xffffffffu;
CacheImage g_cache_images[kMaxCacheImages];
uint32_t g_ncache_images = 0;

void collect_cache_images() {
  const uint64_t base = loader::g_cache.base;
  if (!base) return;
  uint32_t table[2] = {};  // imagesOffset, imagesCount
  if (!read_guest(base + 0x1c0, table, sizeof table) || !table[1]) {
    if (!read_guest(base + 0x18, table, sizeof table)) table[1] = 0;
  }
  uint32_t count = table[1] < kMaxCacheImages - 1 ? table[1] : kMaxCacheImages - 1;
  struct Info {
    uint64_t address, mod_time, inode;
    uint32_t path_offset, pad;
  };
  for (uint32_t i = 0; i < count;) {
    Info chunk[64];
    const uint32_t n = count - i < 64 ? count - i : 64;
    if (!read_guest(base + table[0] + uint64_t{i} * sizeof(Info), chunk, n * sizeof(Info))) break;
    for (uint32_t k = 0; k < n; ++k) g_cache_images[g_ncache_images++] = {chunk[k].address, chunk[k].path_offset, 0};
    i += n;
  }
  // dyld is in the cache, and not always in its table.
  const uint64_t dyld = loader::g_cache.dyld_mh;
  if (!dyld) return;
  for (uint32_t i = 0; i < g_ncache_images; ++i)
    if (g_cache_images[i].addr == dyld) return;
  g_cache_images[g_ncache_images++] = {dyld, kDyldPath, 0};
}

void cache_image_path(const CacheImage& c, char* out, size_t cap) {
  if (c.path == kDyldPath) snprintf(out, cap, "/usr/lib/dyld");
  else read_guest_string(loader::g_cache.base + c.path, out, cap);
}

// The image an address of code is in: its place in g_images, or kNoImage.
uint16_t find_image(uint64_t a) {
  for (uint32_t i = 0; i < g_nimages; ++i)
    if (a >= g_images[i].base && a - g_images[i].base < g_images[i].size) return static_cast<uint16_t>(i);
  if (!in_cache(a)) return kNoImage;
  // In the cache: the image whose header is the nearest below, if its text reaches the address.
  CacheImage* best = nullptr;
  for (uint32_t i = 0; i < g_ncache_images; ++i) {
    CacheImage& c = g_cache_images[i];
    if (c.addr <= a && (!best || c.addr > best->addr)) best = &c;
  }
  if (!best || best->image) return kNoImage;  // (an image already listed did not hold it above)
  ImageFacts f;
  if (!facts_at(best->addr, &f) || !f.has_text || a - best->addr >= f.text_vmsize) return kNoImage;
  static char path[1024];
  cache_image_path(*best, path, sizeof path);
  const int at = add_image(best->addr, f, path);
  if (at < 0) return kNoImage;
  best->image = static_cast<uint16_t>(at + 1);
  return static_cast<uint16_t>(at);
}

// ---- Threads --------------------------------------------------------------------------------------

struct Thread {
  uint64_t id;
  uint32_t first, count;  // its frames in g_frames
};
Thread g_threads[kMaxThreads];
uint32_t g_nthreads = 0;
uint64_t g_frames[kMaxFramePool];
uint16_t g_frame_images[kMaxFramePool];
uint32_t g_nframes = 0;
ReportThread g_others[kMaxThreads];

// A thread's frames: where it is, then the return addresses of the frame records from fp
// outwards. The link register goes between them unless the first record already returns there
// (in a function that has not made its record yet, or needs none, lr is the only trace of the
// caller; elsewhere it may name a call already returned from).
void walk(uint64_t id, uint64_t pc, uint64_t lr, uint64_t fp) {
  if (g_nthreads == kMaxThreads) return;
  Thread& t = g_threads[g_nthreads++];
  t.id = id;
  t.first = g_nframes;
  auto push = [&](uint64_t a) {
    if (g_nframes < kMaxFramePool && g_nframes - t.first < kMaxFrames) g_frames[g_nframes++] = a;
  };
  push(pc & kAddressBits);
  lr &= kAddressBits;
  bool lr_due = vm::in_guest(lr);
  for (uint32_t i = 0; i < kMaxFrames && vm::in_guest(fp) && (fp & 7) == 0; ++i) {
    uint64_t record[2];
    if (!read_guest(fp, record, sizeof record)) break;
    const uint64_t ret = record[1] & kAddressBits;
    if (lr_due) {
      if (ret != lr) push(lr);
      lr_due = false;
    }
    if (!vm::in_guest(ret)) break;
    push(ret);
    if (record[0] <= fp) break;
    fp = record[0];
  }
  if (lr_due) push(lr);
  t.count = g_nframes - t.first;
}

// ---- The file ---------------------------------------------------------------------------------------

struct File {
  int fd = -1;
  bool failed = false;
};

bool flush_to_file(void* ctx, const char* p, size_t n) {
  File* f = static_cast<File*>(ctx);
  while (n) {
    ssize_t w = write(f->fd, p, n);
    if (w < 0 && errno == EINTR) continue;
    if (w <= 0) {
      f->failed = true;
      return false;
    }
    p += w;
    n -= static_cast<size_t>(w);
  }
  return true;
}

char g_host_dir[path::kMax];

// The reports' directory on the host, made (with its parent, Logs) where the Data volume has
// none yet. False where it cannot be: a root with no /private/var/mobile/Library, for one.
bool report_dir() {
  for (const char* guest : {kDirParent, kDir}) {
    if (path::resolve(guest, true, g_host_dir) != 0) return false;
    if (mkdir(g_host_dir, 0755) == 0) darwin::set_owner(g_host_dir, -1, kMobile, kMobile);
    else if (errno != EEXIST) return false;
  }
  return strlen(g_host_dir) + 400 < sizeof g_host_dir;
}

// How many reports named NAME-<digit>...ips the directory got in the last kRecentSeconds.
int recent_reports(const char* name, int64_t now) {
  int dir = open(g_host_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dir < 0) return 0;
  const size_t name_len = strlen(name);
  static char buf[1 << 14];
  int recent = 0;
  uint32_t seen = 0;
  for (long n; seen < 100000 && (n = syscall(SYS_getdents64, dir, buf, sizeof buf)) > 0;) {
    for (long at = 0; at + 19 < n; ++seen) {
      // linux_dirent64: ino, off, reclen (u16 at 16), type, name (at 19)
      uint16_t len;
      memcpy(&len, buf + at + 16, 2);
      if (len < 20 || len > n - at) break;
      const char* entry = buf + at + 19;
      at += len;
      const size_t entry_len = strnlen(entry, static_cast<size_t>(len) - 19);
      if (entry_len < name_len + 6 || strncmp(entry, name, name_len) || entry[name_len] != '-' ||
          entry[name_len + 1] < '0' || entry[name_len + 1] > '9' || memcmp(entry + entry_len - 4, ".ips", 4))
        continue;
      struct stat st;
      if (fstatat(dir, entry, &st, AT_SYMLINK_NOFOLLOW) == 0 && now - st.st_mtime < kRecentSeconds) ++recent;
    }
  }
  close(dir);
  return recent;
}

// ---- The report ---------------------------------------------------------------------------------------

struct Cause {
  int dsig = 0;            // the Darwin signal the process ends on
  bool fault = false;      // a fault (si and the registers' fault words mean something)
  const siginfo_t* si = nullptr;
  const ucontext_t* uc = nullptr;  // the ending thread's guest registers, or null
  bool reason = false;     // ended with a reason of its own
  uint64_t reason_namespace = 0, reason_code = 0, reason_flags = 0, reason_text = 0;
};

// The ESR_EL1 Linux leaves with a fault's registers: a record {magic "ESR\1", size, esr} among
// those in the signal frame's reserved space (the kernel's uapi asm/sigcontext.h).
uint64_t fault_esr(const ucontext_t* uc) {
  const auto* p = reinterpret_cast<const uint8_t*>(uc->uc_mcontext.__reserved);
  const size_t cap = sizeof uc->uc_mcontext.__reserved;
  for (size_t off = 0; off + 16 <= cap;) {
    uint32_t magic, size;
    memcpy(&magic, p + off, 4);
    memcpy(&size, p + off + 4, 4);
    if (!magic || size < 8 || size > cap - off) break;
    if (magic == 0x45535201) {
      uint64_t esr;
      memcpy(&esr, p + off + 8, 8);
      return esr;
    }
    off += size;
  }
  return 0;
}

void value_object(Json& j, const char* key, uint64_t v) {
  j.key(key);
  j.begin_object();
  j.field("value", v);
  j.end_object();
}

void write_exception(Json& j, const Cause& c) {
  uint64_t codes[2] = {0, 0};
  const char* subtype = nullptr;
  if (c.fault && c.si && c.uc) {
    const uint64_t addr = reinterpret_cast<uint64_t>(c.si->si_addr);
    const uint64_t pc = c.uc->uc_mcontext.pc & kAddressBits;
    if (c.dsig == kSigSegv) {
      codes[0] = c.si->si_code == SEGV_ACCERR ? 2 : 1;
      codes[1] = addr;
      subtype = codes[0] == 2 ? "KERN_PROTECTION_FAILURE" : "KERN_INVALID_ADDRESS";
    } else if (c.dsig == kSigBus) {
      codes[0] = c.si->si_code == BUS_ADRALN ? 0x101 : 2;
      codes[1] = addr;
      subtype = codes[0] == 2 ? "KERN_PROTECTION_FAILURE" : "EXC_ARM_DA_ALIGN";
    } else if (c.dsig == kSigIll) {
      uint32_t insn = 0;
      read_guest(pc, &insn, sizeof insn);
      codes[0] = 1;  // EXC_ARM_UNDEFINED
      codes[1] = insn;
    } else if (c.dsig == kSigTrap) {
      codes[0] = 1;  // EXC_ARM_BREAKPOINT
      codes[1] = pc;
    }
  }
  char a[19], b[19], text[80];
  format_hex64(codes[0], a);
  format_hex64(codes[1], b);
  j.key("exception");
  j.begin_object();
  snprintf(text, sizeof text, "%s, %s", a, b);
  j.field("codes", text);
  j.key("rawCodes");
  j.begin_array();
  j.number(codes[0]);
  j.number(codes[1]);
  j.end_array();
  j.field("type", exception_type(c.dsig, c.fault));
  j.field("signal", signal_name(c.dsig));
  if (subtype) {
    snprintf(text, sizeof text, "%s at %s", subtype, b);
    j.field("subtype", text);
  }
  j.end_object();
}

void write_termination(Json& j, const Cause& c, const char* name, int32_t pid) {
  j.key("termination");
  j.begin_object();
  if (c.reason) {
    static char text[2048];
    text[0] = 0;
    if (c.reason_text) read_guest_string(c.reason_text, text, sizeof text);
    j.field("flags", c.reason_flags);
    j.field("code", c.reason_code);
    j.key("namespace");
    if (const char* ns = reason_namespace_name(c.reason_namespace)) {
      j.string(ns);
    } else {
      char number[24];
      number[append_decimal(number, 0, c.reason_namespace)] = 0;
      j.string(number);
    }
    if (text[0]) {
      j.field("indicator", text);
      j.key("reasons");
      j.begin_array();
      j.string(text);
      j.end_array();
    }
    j.field("byProc", name);
  } else {
    j.field("flags", uint64_t{0});
    j.field("code", static_cast<uint64_t>(c.dsig));
    j.field("namespace", "SIGNAL");
    j.field("indicator", signal_indicator(c.dsig));
    j.field("byProc", c.fault ? "exc handler" : name);
  }
  j.field("byPid", static_cast<uint64_t>(pid));
  j.end_object();
}

// "asi": what the images left for the crash reporter in their __crash_info sections (abort()'s
// "abort() called", an assertion's text, the Swift runtime's fatal error), by image name.
void write_application_info(Json& j) {
  bool any = false;
  static char text[2048], path[1024];
  auto image = [&](uint64_t addr, const char* name, const CacheImage* cached) {
    ImageFacts f;
    if (!facts_at(addr, &f) || !f.crash_info || !f.has_text) return;
    uint64_t fields[5];  // version, message, signature, backtrace, message2
    if (!read_guest(f.crash_info + (addr - f.text_vmaddr), fields, sizeof fields)) return;
    bool mine = false;
    for (int k : {1, 2, 4}) {
      if (!fields[k] || !read_guest_string(fields[k], text, sizeof text)) continue;
      if (!any) {
        j.key("asi");
        j.begin_object();
        any = true;
      }
      if (!mine) {
        if (cached) {
          cache_image_path(*cached, path, sizeof path);
          name = path;
        }
        j.key(base_name(name));
        j.begin_array();
        mine = true;
      }
      j.string(text);
    }
    if (mine) j.end_array();
  };
  for (uint32_t i = 0; i < g_nfile_images; ++i) image(g_images[i].base, g_names + g_images[i].path, nullptr);
  for (uint32_t i = 0; i < g_ncache_images; ++i) image(g_cache_images[i].addr, "", &g_cache_images[i]);
  if (any) j.end_object();
}

void write_thread(Json& j, const Thread& t, const Cause* crashed, uint16_t unknown_image) {
  j.begin_object();
  j.field("id", t.id);
  if (crashed) {
    j.field_bool("triggered", true);
    if (const ucontext_t* uc = crashed->uc) {
      const auto& m = uc->uc_mcontext;
      j.key("threadState");
      j.begin_object();
      j.key("x");
      j.begin_array();
      for (int i = 0; i < 29; ++i) {
        j.begin_object();
        j.field("value", static_cast<uint64_t>(m.regs[i]));
        j.end_object();
      }
      j.end_array();
      j.field("flavor", "ARM_THREAD_STATE64");
      value_object(j, "lr", m.regs[30]);
      value_object(j, "cpsr", m.pstate & 0xffffffffu);
      value_object(j, "fp", m.regs[29]);
      value_object(j, "sp", m.sp);
      j.key("esr");
      j.begin_object();
      j.field("value", crashed->fault ? fault_esr(uc) & 0xffffffffu : 0);
      j.field("description", "");
      j.end_object();
      value_object(j, "pc", m.pc);
      value_object(j, "far", crashed->fault && crashed->si ? reinterpret_cast<uint64_t>(crashed->si->si_addr) : 0);
      j.end_object();
    }
  }
  j.key("frames");
  j.begin_array();
  for (uint32_t i = t.first; i < t.first + t.count; ++i) {
    const uint16_t im = g_frame_images[i];
    j.begin_object();
    j.field("imageOffset", im == kNoImage ? g_frames[i] : g_frames[i] - g_images[im].base);
    j.field("imageIndex", uint64_t{im == kNoImage ? unknown_image : im});
    j.end_object();
  }
  j.end_array();
  j.end_object();
}

const char* os_name() { return identity::watch() ? "Watch OS" : identity::mac() ? "macOS" : "iPhone OS"; }

void sanitized_name(char* out, size_t cap) {
  const char* base = base_name(g_exe_path);
  size_t n = 0;
  for (; base[n] && n + 1 < cap; ++n) out[n] = static_cast<unsigned char>(base[n]) < 0x20 ? '_' : base[n];
  out[n] = 0;
  if (!n) snprintf(out, cap, "unknown");
}

void random_uuid(uint8_t out[16], const struct timespec& now) {
  if (syscall(SYS_getrandom, out, 16, 1 /* GRND_NONBLOCK */) != 16) {
    uint64_t a = static_cast<uint64_t>(now.tv_sec) * 1000000007ull ^ static_cast<uint64_t>(now.tv_nsec) << 17;
    uint64_t b = static_cast<uint64_t>(syscall(SYS_gettid)) * 0x9E3779B97F4A7C15ull ^ commpage::absolute_time();
    memcpy(out, &a, 8);
    memcpy(out + 8, &b, 8);
  }
  out[6] = static_cast<uint8_t>((out[6] & 0x0f) | 0x40);  // version 4
  out[8] = static_cast<uint8_t>((out[8] & 0x3f) | 0x80);
}

char g_json[1 << 16];

// Writes the report. False with *why set where it was given up; *skipped where it was not due.
bool write_report(const Cause& c, char* guest_path, size_t guest_path_cap, const char** why, bool* skipped) {
  char name[128];
  sanitized_name(name, sizeof name);
  const int32_t pid = proc::self_pid();
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);

  if (!report_dir()) return *why = "no CrashReporter directory", false;
  if (recent_reports(name, now.tv_sec) >= kRecentMax) return *skipped = true, false;

  // What stands where: the other threads first, so that nothing moves while the rest is read.
  uint64_t self_id = 0;
  const uint32_t nothers = stop_threads_for_report(g_others, kMaxThreads - 1, kStopThreadsMs, &self_id);
  collect_file_images();
  collect_cache_images();
  if (c.uc) {
    const auto& m = c.uc->uc_mcontext;
    walk(self_id, m.pc, m.regs[30], m.regs[29]);
  } else {
    g_threads[g_nthreads++] = {self_id, 0, 0};
  }
  for (uint32_t i = 0; i < nothers; ++i) {
    const ReportThread& o = g_others[i];
    if (vm::in_guest(o.pc & kAddressBits)) walk(o.id, o.pc, o.lr, o.fp);
  }
  bool unknown = false;
  for (uint32_t i = 0; i < g_nframes; ++i) {
    g_frame_images[i] = find_image(g_frames[i]);
    if (g_frame_images[i] == kNoImage) unknown = true;
  }

  static char tmp[path::kMax + 256], dest[path::kMax + 256];
  snprintf(tmp, sizeof tmp, "%s/.%s.%d.tmp", g_host_dir, name, pid);
  File file;
  file.fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
  if (file.fd < 0) return *why = "the file cannot be made", false;
  Json j(g_json, sizeof g_json, flush_to_file, &file);

  const identity::Identity& id = identity::get();
  uint8_t incident_bytes[16];
  random_uuid(incident_bytes, now);
  char incident[37], uuid[37], stamp[40], text[160];
  format_uuid(incident_bytes, incident, true);
  static const uint8_t kNoUuid[16] = {};
  format_uuid(g_main_image >= 0 ? g_images[g_main_image].uuid : kNoUuid, uuid);

  // The header: one line.
  j.begin_object();
  j.field("app_name", name);
  format_timestamp(now.tv_sec, static_cast<uint32_t>(now.tv_nsec), 2, stamp);
  j.field("timestamp", stamp);
  j.field("app_version", "");
  j.field("slice_uuid", uuid);
  j.field("build_version", "");
  j.field("platform", uint64_t{identity::watch() ? 4u : identity::mac() ? 1u : 2u});
  j.field("share_with_app_devs", uint64_t{0});
  j.field("bug_type", "309");
  snprintf(text, sizeof text, "%s %s (%s)", os_name(), id.os_version, id.os_build);
  j.field("os_version", text);
  j.field("incident_id", incident);
  j.field("name", name);
  j.end_object();
  j.newline();

  // The body.
  const uint64_t ticks = commpage::absolute_time();
  auto nanoseconds = [](uint64_t t) {
    return static_cast<uint64_t>(static_cast<unsigned __int128>(t) * commpage::kTimebaseNumer / commpage::kTimebaseDenom);
  };
  j.begin_object();
  j.field("uptime", nanoseconds(ticks) / 1000000000u);
  j.field("procRole", "Unspecified");
  j.field("version", uint64_t{2});
  j.field("userID", uint64_t{proc::cred().ruid});
  j.field("deployVersion", uint64_t{210});
  j.field("modelCode", id.machine);
  j.field("coalitionID", uint64_t{0});
  j.key("osVersion");
  j.begin_object();
  snprintf(text, sizeof text, "%s %s", os_name(), id.os_version);
  j.field("train", text);
  j.field("build", id.os_build);
  j.field("releaseType", "User");
  j.end_object();
  format_timestamp(now.tv_sec, static_cast<uint32_t>(now.tv_nsec), 4, stamp);
  j.field("captureTime", stamp);
  j.field("incident", incident);
  j.field("pid", static_cast<uint64_t>(pid));
  j.field("cpuType", "ARM-64");
  j.field("procName", name);
  j.field("procPath", g_exe_path);
  const int32_t ppid = proc::ppid_of(pid);
  proc::Info parent;
  if (ppid > 0 && proc::info_of_pid(ppid, &parent)) {
    parent.comm[sizeof parent.comm - 1] = 0;
    j.field("parentProc", parent.comm);
  }
  if (ppid >= 0) j.field("parentPid", static_cast<uint64_t>(ppid));
  if (const uint64_t started = proc::start_abstime_of(pid); started && started <= ticks) {
    // The launch, from how long ago it was on the guest's clock.
    const uint64_t ago = nanoseconds(ticks - started);
    int64_t sec = now.tv_sec - static_cast<int64_t>(ago / 1000000000u);
    int64_t nsec = now.tv_nsec - static_cast<int64_t>(ago % 1000000000u);
    if (nsec < 0) nsec += 1000000000, --sec;
    format_timestamp(sec, static_cast<uint32_t>(nsec), 4, stamp);
    j.field("procLaunch", stamp);
  }
  write_exception(j, c);
  write_termination(j, c, name, pid);
  write_application_info(j);
  j.field("faultingThread", uint64_t{0});
  const uint16_t unknown_image = static_cast<uint16_t>(g_nimages);
  j.key("threads");
  j.begin_array();
  for (uint32_t i = 0; i < g_nthreads; ++i) write_thread(j, g_threads[i], i == 0 ? &c : nullptr, unknown_image);
  j.end_array();
  j.key("usedImages");
  j.begin_array();
  for (uint32_t i = 0; i < g_nimages; ++i) {
    const Image& im = g_images[i];
    const char* path = g_names + im.path;
    format_uuid(im.uuid, uuid);
    j.begin_object();
    j.field("source", "P");
    j.field("arch", im.arm64e ? "arm64e" : "arm64");
    j.field("base", im.base);
    j.field("size", im.size);
    j.field("uuid", uuid);
    j.field("path", path);
    j.field("name", base_name(path));
    j.end_object();
  }
  if (unknown) {
    // Where the frames that are in no image point, as the format has it.
    j.begin_object();
    j.field("source", "A");
    j.field("base", uint64_t{0});
    j.field("size", uint64_t{0});
    j.field("uuid", "00000000-0000-0000-0000-000000000000");
    j.end_object();
  }
  j.end_array();
  if (loader::g_cache.base) {
    format_uuid(loader::g_cache.uuid, uuid);
    j.key("sharedCache");
    j.begin_object();
    j.field("base", loader::g_cache.base);
    j.field("size", loader::g_cache.size);
    j.field("uuid", uuid);
    j.end_object();
  }
  j.field("vmSummary", "");
  j.key("legacyInfo");
  j.begin_object();
  j.key("threadTriggered");
  j.begin_object();
  j.end_object();
  j.end_object();
  j.end_object();
  j.newline();

  bool ok = j.finish() && !file.failed;
  // The owner and mode the guest sees, before the file has its name.
  if (ok) {
    darwin::set_owner(nullptr, file.fd, kMobile, kMobile);
    darwin::set_guest_mode(nullptr, file.fd, 0644);
  }
  if (close(file.fd) != 0) ok = false;
  if (!ok) {
    unlink(tmp);
    return *why = "the file cannot be written", false;
  }
  // NAME-DATE.ips, or NAME-DATE-1.ips and so on where there is one already.
  char date[24];
  format_file_time(now.tv_sec, date);
  for (int k = 0; k < 100; ++k) {
    char suffix[8] = "";
    if (k) snprintf(suffix, sizeof suffix, "-%d", k);
    snprintf(dest, sizeof dest, "%s/%s-%s%s.ips", g_host_dir, name, date, suffix);
    if (syscall(SYS_renameat2, AT_FDCWD, tmp, AT_FDCWD, dest, 1 /* RENAME_NOREPLACE */) != 0) {
      if (errno == EEXIST) continue;
      if (errno != ENOSYS && errno != EINVAL) break;
      // A file system without it: look, then rename.
      struct stat st;
      if (lstat(dest, &st) == 0) continue;
      if (rename(tmp, dest) != 0) break;
    }
    snprintf(guest_path, guest_path_cap, "%s/%s-%s%s.ips", kDir, name, date, suffix);
    return true;
  }
  unlink(tmp);
  return *why = "the file cannot be named", false;
}

void report(const Cause& c) {
  // Without a process table there is no system to report to (a test of the kernel's own).
  if (!proc::events_word()) return;
  int none = 0;
  if (!g_state.compare_exchange_strong(none, 1, std::memory_order_acq_rel)) {
    // Another thread of this process is at it, or was: this one's end waits for the file (two
    // seconds at most), and writes none of its own.
    for (int i = 0; i < 200 && g_state.load(std::memory_order_acquire) == 1; ++i) {
      struct timespec ts = {0, 10 * 1000 * 1000};
      nanosleep(&ts, nullptr);
    }
    return;
  }
  if (proc::will_shutdown()) {
    // launchd is shutting the system down: on a phone ReportCrash has been stopped with the
    // other services by now, and a process that ends badly while it is told to stop leaves no
    // report. (locationd does at every stop: its SystemStatus publisher re-sends to the
    // systemstatusd that has already gone, until its stack runs out.)
    logf("ikernel: no crash report for %s: the system is shutting down", g_exe_path);
    g_state.store(2, std::memory_order_release);
    return;
  }
  const int saved = errno;
  static char guest_path[path::kMax];
  const char* why = nullptr;
  bool skipped = false;
  if (write_report(c, guest_path, sizeof guest_path, &why, &skipped))
    logf("ikernel: crash report %s", guest_path);
  else if (skipped)
    logf("ikernel: no crash report for %s: %d in the last %d seconds", g_exe_path, kRecentMax, kRecentSeconds);
  else
    logf("ikernel: no crash report for %s: %s (%s)", g_exe_path, why ? why : "?", strerror(errno));
  g_state.store(2, std::memory_order_release);
  errno = saved;
}

}  // namespace

void write_fault(int lsig, const siginfo_t* si, const ucontext_t* uc) {
  Cause c;
  c.dsig = proc::linux_signal_to_darwin(lsig);
  c.fault = true;
  c.si = si;
  c.uc = uc;
  report(c);
}

void write_signal(int dsig, const ucontext_t* uc) {
  Cause c;
  c.dsig = dsig;
  c.uc = uc;
  report(c);
}

void write_reason(uint64_t reason_namespace, uint64_t code, uint64_t flags, uint64_t text_addr, const ucontext_t* uc) {
  Cause c;
  c.dsig = kSigAbrt;
  c.uc = uc;
  c.reason = true;
  c.reason_namespace = reason_namespace;
  c.reason_code = code;
  c.reason_flags = flags;
  c.reason_text = text_addr;
  report(c);
}

void signal_to_self(int dsig, uint32_t blocked, const ucontext_t* uc) {
  if (dsig < 1 || dsig > 31 || !default_action_is_core(dsig)) return;
  if ((blocked & (1u << (dsig - 1))) || !guest_signal_is_default(dsig)) return;
  const int lsig = proc::darwin_signal_to_linux(dsig);
  if (lsig <= 0) return;  // (SIGEMT: Linux on arm64 has none)
  logf("ikernel: guest sends itself signal %d, which it left at its default action (%s pid %d)", dsig, g_exe_path,
       proc::self_pid());
  if (uc) log_guest_frames(uc->uc_mcontext.regs[29]);
  log_crash_messages();
  write_signal(dsig, uc);
  trap::guest_crashed(lsig);
}

}  // namespace idroid::crashreport
