// SPDX-License-Identifier: GPL-3.0-or-later
// The Carryseed VM on libkrun, with the Mac's GPU (docs/mac-gpu.md): libkrun in place of QEMU.
//
//   krun-vm KRUN.dylib GPU-HOST IMAGE ROOTFS DATA SOCKETS-DIR CPUS RAM-MIB [CONSOLE]
//
// The 2 GiB of the guest's RAM that hold its 1 GiB huge pages, the GPU region and the surface
// RAM, are one anonymous shared memory object (shm_open, never on disk), which libkrun maps there
// (krun_set_ram_fd_at, a patch of ours) and gpu-host maps too (--guest-ram /dev/fd/N). The rest
// of RAM is libkrun's own, and free page reporting gives what the guest frees back to the Mac. ikernel reaches gpu-host through vsock port 5555,
// which libkrun joins to SOCKETS-DIR/gpu.sock; the service's ports (27042 panel ... 27046 camera)
// and 27044 (shutdown) are SOCKETS-DIR/PORT.sock, which the Mac side connects to, as to the
// Virtualization.framework VM's vsock. With CARRYSEED_GVPROXY=PATH, gvproxy (gvisor-tap-vsock,
// podman's network on macOS) gives the guest a NAT network: virtio-net over SOCKETS-DIR/net.sock. The VM's console goes to CONSOLE (SOCKETS-DIR/console.log).
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/event.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

#define RAM_BASE 0x80000000ull  // libkrun's aarch64 RAM, without firmware
// The guest's kernel takes its two 1 GiB huge pages from the top of RAM (memblock allocates top
// down), the highest two whole GiBs below its own early allocations (memory map, page tables:
// about 18 MiB a GiB of RAM, 32 counted): 0x240000000 and 0x280000000 with 10 GiB.
// shared_object_at() puts the object there. gpu-host refuses a page outside the object, so a
// kernel that put them elsewhere would boot without a GPU and stop (docker/entrypoint.sh). The
// first GiB of RAM holds the kernel, so RAM starts at 3.25 GiB: that GiB, the two huge pages and
// 256 MiB on top (iOS then has 1.25 GiB).
// cma=0: the kernel's 32 MiB DMA area goes below 4 GiB, which with a small RAM is one of
// those GiBs, and the second huge page then found no room (the surfaces were copied instead).
#define SHARED_MIB 2048ull
#define GIB (1ull << 30)
// The guest's DAMON_RECLAIM (vm/kernel.config) pages out what was not touched for 30 seconds,
// whatever the free memory (watermarks off), so a page read once at boot or by an app long
// closed does not stay with the Mac: free page reporting gives the freed pages back. It watches
// RAM below the shared object only: the GPU's huge pages are never touched by the CPU, so they
// look coldest, and trying to page them out took its whole time budget.
#define DAMON_RECLAIM                                                                    \
  "damon_reclaim.min_age=30000000 damon_reclaim.wmarks_high=1000 damon_reclaim.wmarks_mid=999 " \
  "damon_reclaim.wmarks_low=0 damon_reclaim.enabled=Y"
// Where the shared object goes in a RAM of ram_mib (see SHARED_MIB).
static uint64_t shared_object_at(uint64_t ram_mib) {
  const uint64_t end = RAM_BASE + (ram_mib << 20);
  const uint64_t early = (ram_mib / 1024 * 32 > 256 ? ram_mib / 1024 * 32 : 256) << 20;
  uint64_t top = end & ~(GIB - 1);
  if (end - top < early) top -= GIB;
  return top - (SHARED_MIB << 20);
}

// The DAX window for a shared cache folder: room for every 2 MiB chunk of its files at once.
// Linux's virtio-fs reclaims chunks once less than 20% of the window is free, and a reclaimed
// chunk was seen still mapped in an iOS process: its next fetch stopped a vCPU (libkrun's
// "unexpected exception: 0x20"), or ran another file's code once the chunk was set up again.
// A window the whole cache fits in, with 25% free, never reclaims. Each GiB costs the guest
// 16 MiB of page structures. 0 when the folder cannot be read.
static uint64_t dax_window_bytes(const char* dir) {
  DIR* d = opendir(dir);
  if (!d) return 0;
  const uint64_t chunk = 2ull << 20;
  uint64_t chunks = 0;
  struct dirent* e;
  while ((e = readdir(d))) {
    struct stat st;
    if (fstatat(dirfd(d), e->d_name, &st, 0) == 0 && S_ISREG(st.st_mode))
      chunks += ((uint64_t)st.st_size + chunk - 1) / chunk;
  }
  closedir(d);
  const uint64_t need = chunks * chunk * 4 / 3;
  return (need + GIB - 1) / GIB * GIB;
}

// 27048: the port for forwards (vm/vsock-relay's any:27048; the app's `forward`).
static const uint32_t ports[] = {27042, 27043, 27044, 27045, 27046, 8080, 27048};
// CARRYSEED_DEBUG_SHELL=1 (development): a root shell in the VM's Linux on SOCKETS-DIR/27047.sock.
static const uint32_t debug_shell_port = 27047;

// The VM lasts no longer than the process that started it (Carryseed.app): when that ends, by
// a crash, a kill or a Force Quit, the guest is asked to shut down (port 27044, as the app asks)
// and the VM ends at its power-off, or after 15 seconds regardless. A VM left behind would keep
// DATA open, and the app started again would start a second VM on it: two Linux kernels on one
// ext4, which ruined a data disk.
static const char* sockets_dir;
static pid_t starter;
static void* watch_starter(void* unused) {
  int kq = kqueue();
  struct kevent change;
  EV_SET(&change, starter, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
  // A starter gone before the watch is set up (or never there) counts as gone.
  if (kq >= 0 && kevent(kq, &change, 1, NULL, 0, NULL) == 0 && getppid() == starter) {
    struct kevent event;
    while (kevent(kq, NULL, 0, &event, 1, NULL) < 0 && errno == EINTR) {
    }
  }
  fprintf(stderr, "krun-vm: the app that started the VM has ended; shutting the guest down\n");
  struct sockaddr_un addr = {.sun_family = AF_UNIX};
  snprintf(addr.sun_path, sizeof addr.sun_path, "%s/27044.sock", sockets_dir);
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd >= 0) {
    connect(fd, (struct sockaddr*)&addr, sizeof addr);
    close(fd);
  }
  sleep(15);
  fprintf(stderr, "krun-vm: the guest did not power off in 15 seconds; ending the VM\n");
  _exit(1);
}

// Waits up to 10 seconds for the process `child` to make its socket `path`. False where it ended
// without one.
static bool wait_for_socket(const char* path, pid_t child) {
  struct stat st;
  for (int ms = 0; ms < 10000; ms++) {
    if (stat(path, &st) == 0) return true;
    if (waitpid(child, NULL, WNOHANG) != 0) return false;
    usleep(1000);
  }
  return false;
}

static void* krun;
static void* sym(const char* name) {
  void* f = dlsym(krun, name);
  if (!f) {
    fprintf(stderr, "krun-vm: %s: %s\n", name, dlerror());
    exit(1);
  }
  return f;
}
#define CALL(name, ...)                                                          \
  do {                                                                           \
    int32_t r = ((int32_t(*)())sym(#name))(__VA_ARGS__);                         \
    if (r < 0) {                                                                 \
      fprintf(stderr, "krun-vm: " #name ": %s\n", strerror(-r));                \
      exit(1);                                                                   \
    }                                                                            \
  } while (0)

int main(int argc, char** argv) {
  if (argc != 9 && argc != 10) {
    fprintf(stderr, "usage: krun-vm KRUN.dylib GPU-HOST IMAGE ROOTFS DATA SOCKETS-DIR CPUS RAM-MIB [CONSOLE]\n");
    return 2;
  }
  const char *lib = argv[1], *gpu_host = argv[2], *image = argv[3], *rootfs = argv[4],
             *data = argv[5], *dir = argv[6];
  const int cpus = atoi(argv[7]);
  const uint64_t ram_mib = strtoull(argv[8], NULL, 10);
  // 2 GiB of it the GPU's, in 256 MiB steps. At most 34 GiB: above, the kernel's memory map
  // pushed a huge page below the shared object.
  if (cpus < 1 || cpus > 64 || ram_mib < 3328 || ram_mib > 34816 || ram_mib % 256 ||
      shared_object_at(ram_mib) < RAM_BASE + GIB) {
    fprintf(stderr, "krun-vm: CPUS 1-64, RAM-MIB from 3328 to 34816 in 256 MiB steps\n");
    return 2;
  }
  sockets_dir = dir;
  starter = getppid();

  // One VM a data disk: DATA is locked for as long as this process lives (gpu-host and gvproxy
  // do not inherit the lock; the watcher below lets it go).
  int lock = open(data, O_RDONLY | O_CLOEXEC);
  if (lock < 0) {
    perror("krun-vm: DATA");
    return 1;
  }
  if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
    fprintf(stderr, "krun-vm: %s is in use by another VM\n", data);
    return 1;
  }

  // The RAM: named only for the moment it takes to open it.
  char name[64];
  snprintf(name, sizeof name, "/carryseed-ram.%d", getpid());
  int ram = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
  if (ram < 0) {
    perror("krun-vm: shm_open");
    return 1;
  }
  shm_unlink(name);
  if (ftruncate(ram, (off_t)(SHARED_MIB << 20)) != 0) {
    perror("krun-vm: ftruncate");
    return 1;
  }

  // gpu-host, over the same memory, before the guest can ask for it: it inherits the object.
  fcntl(ram, F_SETFD, 0);
  char sock[1024], ram_path[32], ram_base[32];
  const uint64_t shared_at = shared_object_at(ram_mib);
  snprintf(ram_base, sizeof ram_base, "0x%llx", shared_at);
  snprintf(sock, sizeof sock, "%s/gpu.sock", dir);
  snprintf(ram_path, sizeof ram_path, "/dev/fd/%d", ram);
  unlink(sock);
  // With CARRYSEED_DISPLAY=SOCKET gpu-host draws the screen into a layer of its own, which the
  // app shows in its window (gpu/host/display_out_mac.mm); CARRYSEED_MODE=WxH is its size.
  const char* display = getenv("CARRYSEED_DISPLAY");
  const char* mode = getenv("CARRYSEED_MODE");
  char* host_argv[] = {(char*)gpu_host, "--unix", sock, "--guest-ram", ram_path,
                       "--guest-ram-base", ram_base, NULL, NULL, NULL, NULL, NULL};
  if (display && *display) {
    host_argv[7] = "--display";
    host_argv[8] = (char*)display;
    host_argv[9] = "--mode";
    host_argv[10] = (char*)(mode && *mode ? mode : "1170x2532");
  }
  pid_t host;
  if ((errno = posix_spawn(&host, gpu_host, NULL, NULL, host_argv, environ)) != 0) {
    perror("krun-vm: gpu-host");
    return 1;
  }

  // The network, before the VM: gvproxy's DHCP gives eth0 192.168.127.2, its DNS the Mac's.
  // It starts beside gpu-host.
  pid_t net = 0;
  char net_sock[1024];
  snprintf(net_sock, sizeof net_sock, "%s/net.sock", dir);
  const char* gvproxy = getenv("CARRYSEED_GVPROXY");
  if (gvproxy && *gvproxy) {
    char listen[1100];
    snprintf(listen, sizeof listen, "unixgram://%s", net_sock);
    unlink(net_sock);
    char* net_argv[] = {(char*)gvproxy, "-listen-vfkit", listen, "-ssh-port", "-1", NULL};
    if ((errno = posix_spawn(&net, gvproxy, NULL, NULL, net_argv, environ)) != 0) {
      perror("krun-vm: gvproxy");
      kill(host, SIGTERM);
      return 1;
    }
  }
  if (!wait_for_socket(sock, host)) {
    fprintf(stderr, "krun-vm: gpu-host did not listen on %s\n", sock);
    if (net) kill(net, SIGTERM);
    kill(host, SIGTERM);
    return 1;
  }
  if (net && !wait_for_socket(net_sock, net)) {
    fprintf(stderr, "krun-vm: gvproxy did not listen on %s\n", net_sock);
    kill(net, SIGTERM);
    kill(host, SIGTERM);
    return 1;
  }

  // krun_start_enter() exits this process when the guest powers off: a watcher ends gpu-host
  // then, as it does if this process dies any other way.
  int alive[2];
  if (pipe(alive) != 0) return 1;
  pid_t watcher = fork();
  if (watcher == 0) {
    close(alive[1]);
    close(lock);
    char byte;
    while (read(alive[0], &byte, 1) != 0 && errno == EINTR) {
    }
    if (net) kill(net, SIGTERM);
    kill(host, SIGTERM);
    // gpu-host quiesces and ends (gpu-host.cpp, exit_on_sigterm: 2.5 s at most). It is this
    // process's sibling, not its child, so waitpid cannot say when; a signal 0 does.
    for (int i = 0; i < 300 && kill(host, 0) == 0; i++) usleep(10000);
    kill(host, SIGKILL);
    if (net) kill(net, SIGKILL);
    _exit(0);
  }
  close(alive[0]);
  fcntl(alive[1], F_SETFD, FD_CLOEXEC);
  pthread_t thread;
  if (pthread_create(&thread, NULL, watch_starter, NULL) != 0) return 1;

  // libkrun writes to the Mac side's sockets, which hang up at will: a write to one that has
  // must fail, not end the VM (SIGPIPE's default).
  signal(SIGPIPE, SIG_IGN);
  // libkrun binds its end of the network's socket in TMPDIR (krun-net-PID-N.sock): keep it in
  // SOCKETS-DIR, whose path is short, below sockaddr_un's 104 bytes whatever the caller's TMPDIR.
  setenv("TMPDIR", dir, 1);
  krun = dlopen(lib, RTLD_NOW);
  if (!krun) {
    fprintf(stderr, "krun-vm: %s\n", dlerror());
    return 1;
  }
  ((int32_t (*)(uint32_t))sym("krun_set_log_level"))(getenv("KRUN_LOG") ? atoi(getenv("KRUN_LOG")) : 2);  // warnings, to stderr
  int32_t ctx = ((int32_t (*)(void))sym("krun_create_ctx"))();
  if (ctx < 0) return 1;
  CALL(krun_set_vm_config, ctx, (uint8_t)cpus, (uint32_t)ram_mib);
  CALL(krun_set_ram_fd_at, ctx, ram, shared_at);
  // Pages the guest frees are replaced with fresh memory, so the Mac gets them back.
  CALL(krun_set_balloon_free_page_reporting_mode, ctx, 1u /* KRUN_FREE_PAGE_REPORTING_MODE_REPLACE */);
  // Two 1 GiB huge pages: the GPU region and the surface RAM. The RAM is fresh from shm_open, all
  // zero: hugetlb_boot_zeroed (vm/patches) has the guest's kernel not clear them, which took some
  // 80 ms a page at every boot and had the Mac back all 2 GiB, used or not.
  // CARRYSEED_KERNEL_ARGS (development): more ikernel arguments, separated by commas
  // ("--log,missing"), which vm/init hands to ikernel as carryseed.args=.
  char cmdline[1024];
  const char* extra = getenv("CARRYSEED_KERNEL_ARGS");
  // CARRYSEED_PACKAGES: "sileo", "sileo,tweaks", "roothide" or "remove", the Settings
  // switches for the packages (docker/entrypoint.sh), as carryseed.packages=.
  const char* packages = getenv("CARRYSEED_PACKAGES");
  if (packages && strspn(packages, "abcdefghijklmnopqrstuvwxyz,") != strlen(packages)) packages = NULL;
  const char* device = getenv("CARRYSEED_DEVICE");
  if (device && strspn(device, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789,") != strlen(device)) {
    fprintf(stderr, "krun-vm: invalid CARRYSEED_DEVICE\n");
    return 1;
  }
  // CARRYSEED_REFRESH: how often iOS draws at most, in Hz (the Mac's screen's), as
  // carryseed.refresh=. Without it, vm/init's 60.
  char refresh[40] = "";
  const char* hz_env = getenv("CARRYSEED_REFRESH");
  const int hz = hz_env ? atoi(hz_env) : 0;
  if (hz >= 10 && hz <= 240) snprintf(refresh, sizeof refresh, " carryseed.refresh=%d", hz);
  // CARRYSEED_SHARED_CACHE=DIR: the iOS shared cache (dyld_shared_cache_*, patched by fwprep)
  // from a folder of the Mac, read-only through virtio-fs with DAX: iOS maps the Mac's own file
  // pages, which every device shares and macOS can drop, instead of copies in each guest's RAM.
  // vm/init mounts it over the data disk's com.apple.dyld (carryseed.sharedcache=1).
  const char* shared_cache = getenv("CARRYSEED_SHARED_CACHE");
  const uint64_t dax_window = shared_cache && *shared_cache ? dax_window_bytes(shared_cache) : 0;
  if (shared_cache && (!dax_window || access(shared_cache, R_OK | X_OK) != 0)) {
    fprintf(stderr, "krun-vm: CARRYSEED_SHARED_CACHE %s: not a folder it can read; starting without\n", shared_cache);
    shared_cache = NULL;
  }
  const char* shell_env = getenv("CARRYSEED_DEBUG_SHELL");
  const bool debug_shell = shell_env && !strcmp(shell_env, "1");
  int cl = snprintf(cmdline, sizeof cmdline,
                    "console=hvc0 root=/dev/vda ro rootfstype=ext4 init=/sbin/carryseed-init quiet "
                    "hugepagesz=1G hugepages=2 hugetlb_boot_zeroed cma=0 " DAMON_RECLAIM
                    " damon_reclaim.monitor_region_start=0x%llx damon_reclaim.monitor_region_end=%s"
                    " carryseed.gpu=vsock:2:5555%s%s%s%s%s%s%s%s%s",
                    RAM_BASE, ram_base, refresh,
                    extra && *extra ? " carryseed.args=" : "", extra && *extra ? extra : "",
                    packages && *packages ? " carryseed.packages=" : "", packages && *packages ? packages : "",
                    device && *device ? " carryseed.device=" : "", device && *device ? device : "",
                    debug_shell ? " carryseed.shell=1" : "", shared_cache ? " carryseed.sharedcache=1" : "");
  if (cl < 0 || (size_t)cl >= sizeof cmdline || (extra && strpbrk(extra, " \t\n"))) {
    fprintf(stderr, "krun-vm: CARRYSEED_KERNEL_ARGS must be short and have no spaces (commas between)\n");
    return 1;
  }
  CALL(krun_set_kernel, ctx, image, 0 /* KRUN_KERNEL_FORMAT_RAW */, NULL, cmdline);
  CALL(krun_disable_implicit_init, ctx);
  CALL(krun_add_disk2, ctx, "root", rootfs, 0 /* KRUN_DISK_FORMAT_RAW */, true);
  CALL(krun_add_disk2, ctx, "data", data, 0, false);
  // The DAX window is guest address space, not RAM (dax_window_bytes()).
  if (shared_cache) CALL(krun_add_virtiofs3, ctx, "sharedcache", shared_cache, dax_window, true);
  if (net) {
    uint8_t mac[6] = {0x5a, 0x94, 0xef, 0xe4, 0x0c, 0xee};
    const uint32_t features = 1u << 0 | 1u << 1 | 1u << 7 | 1u << 10 | 1u << 11 | 1u << 14;  // COMPAT_NET_FEATURES
    CALL(krun_add_net_unixgram, ctx, net_sock, -1, mac, features, 1u /* NET_FLAG_VFKIT */);
  }
  CALL(krun_disable_implicit_vsock, ctx);
  CALL(krun_add_vsock, ctx, 0u);  // no TSI: the guest's kernel is our own
  CALL(krun_add_vsock_port2, ctx, 5555u, sock, false);
  for (size_t i = 0; i < sizeof ports / sizeof *ports; i++) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%u.sock", dir, ports[i]);
    unlink(path);
    CALL(krun_add_vsock_port2, ctx, ports[i], path, true);
  }
  if (debug_shell) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%u.sock", dir, debug_shell_port);
    unlink(path);
    CALL(krun_add_vsock_port2, ctx, debug_shell_port, path, true);
  }
  char console[1024];
  snprintf(console, sizeof console, "%s", argc == 10 ? argv[9] : "");
  if (argc != 10) snprintf(console, sizeof console, "%s/console.log", dir);
  CALL(krun_set_console_output, ctx, console);
  CALL(krun_start_enter, ctx);
  return 1;
}
