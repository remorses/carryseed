// SPDX-License-Identifier: GPL-3.0-or-later

// A process's loaded images, as a debugger or Inspector reads them: task_info(TASK_DYLD_INFO)
// gives where dyld keeps its dyld_all_image_infos (dyld names it to the kernel once it runs),
// and mach_vm_read_overwrite copies that list and each image's path out of the task. First on
// this process's own task, then, as root, on a child's through task_read_for_pid.
#include <mach/mach.h>
#include <mach/task_info.h>
#include <mach-o/dyld_images.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern kern_return_t task_read_for_pid(mach_port_t target, int pid, mach_port_t* t);
extern kern_return_t mach_vm_read_overwrite(vm_map_t, mach_vm_address_t, mach_vm_size_t, mach_vm_address_t,
                                            mach_vm_size_t*);

static int read_mem(mach_port_t task, uint64_t addr, void* out, uint64_t n) {
  mach_vm_size_t got = 0;
  kern_return_t kr = mach_vm_read_overwrite(task, addr, n, (mach_vm_address_t)out, &got);
  return kr == KERN_SUCCESS && got == n ? 0 : -1;
}

// Prints the task's image count and the first image's path; returns the count (-1: failed).
static int images(mach_port_t task, const char* who, char* first, size_t cap) {
  task_dyld_info_data_t info;
  mach_msg_type_number_t cnt = TASK_DYLD_INFO_COUNT;
  kern_return_t kr = task_info(task, TASK_DYLD_INFO, (task_info_t)&info, &cnt);
  printf("%s: task_info %d addr %#llx size %llu format %d\n", who, kr, info.all_image_info_addr,
         info.all_image_info_size, info.all_image_info_format);
  if (kr || !info.all_image_info_addr || info.all_image_info_format != TASK_DYLD_ALL_IMAGE_INFO_64) return -1;
  struct {
    uint32_t version, count;
    uint64_t array;
  } head;
  if (read_mem(task, info.all_image_info_addr, &head, sizeof head)) return printf("%s: header unreadable\n", who), -1;
  struct dyld_image_info entry;
  if (!head.count || read_mem(task, head.array, &entry, sizeof entry))
    return printf("%s: %u images, list unreadable\n", who, head.count), -1;
  char path[1024] = {0};
  for (size_t i = 0; i < sizeof path - 1; i += 64)
    if (read_mem(task, (uint64_t)entry.imageFilePath + i, path + i, 64) || memchr(path + i, 0, 64)) break;
  path[sizeof path - 1] = 0;
  printf("%s: version %u, %u images, first %s at %p\n", who, head.version, head.count, path,
         (void*)entry.imageLoadAddress);
  snprintf(first, cap, "%s", path);
  return (int)head.count;
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc > 1 && !strcmp(argv[1], "child")) {  // the child: say it runs (fd 3), then wait to be read
    write(3, "r", 1);
    pause();
    return 0;
  }
  char mine[1024], theirs[1024];
  int n = images(mach_task_self(), "self", mine, sizeof mine);
  if (n < 2 || !strstr(mine, "dyldinfo")) return 1;
  if (geteuid() != 0) {
    printf("not root: the child is not tried\n");
    printf("done\n");
    return 0;
  }
  int ready[2];
  if (pipe(ready)) return 1;
  pid_t pid = fork();
  if (pid == 0) {
    close(ready[0]);
    char* cargv[] = {argv[0], "child", NULL};
    dup2(ready[1], 3);
    execv(argv[0], cargv);
    _exit(1);
  }
  close(ready[1]);
  char c;
  if (read(ready[0], &c, 1) != 1) return printf("the child did not start\n"), 1;
  mach_port_t task = MACH_PORT_NULL;
  kern_return_t kr = task_read_for_pid(mach_task_self(), pid, &task);
  printf("task_read_for_pid(%d): %d\n", pid, kr);
  int m = kr ? -1 : images(task, "child", theirs, sizeof theirs);
  kill(pid, SIGKILL);
  waitpid(pid, NULL, 0);
  if (m < 2 || strcmp(mine, theirs)) return 1;
  printf("done\n");
  return 0;
}
