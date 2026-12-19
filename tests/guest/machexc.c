// SPDX-License-Identifier: GPL-3.0-or-later

// Mach exceptions reach a task's handler. A thread of the task serves the port given to
// task_set_exception_ports; faults of the main thread arrive as the messages of mach_exc.defs
// (ids 2405 and 2406, answered with the id plus 100):
//   - a read of an unmapped address is EXC_BAD_ACCESS, KERN_INVALID_ADDRESS, the address; the
//     handler's new state (EXCEPTION_STATE) steps over the read and sets its register;
//   - brk is EXC_BREAKPOINT;
//   - with EXCEPTION_DEFAULT the message carries the thread, whose state the handler reads and
//     sets with thread_get_state and thread_set_state while it waits;
//   - task_get_exception_ports tells what was set, types that share a handler as one entry;
//   - a thread's own handler (thread_set_exception_ports) is asked before the task's, and the
//     task's where the thread's refuses;
//   - a child of fork has the handler too, and an exception the handler refuses is the
//     signal it would have been (SIGSEGV ends the child).
// Prints "done" when all hold. The same program passes on XNU (built for macOS).
#include <mach/mach.h>
#include <pthread.h>
#include <ptrauth.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failed;
static void check(int ok, const char* what) {
  if (!ok) { printf("FAILED: %s\n", what); failed = 1; }
}

static mach_port_t port;
static volatile int refuse, refuse_thread, seen;
static volatile int ids[8], ids_seen;
static volatile int last_exception, last_id;
static volatile int64_t last_code[2];

#pragma pack(push, 4)
typedef struct {
  mach_msg_header_t head;
  NDR_record_t ndr;
  exception_type_t exception;
  mach_msg_type_number_t ncode;
  int64_t code[2];
  int flavor;
  mach_msg_type_number_t count;
  natural_t state[614];
} StateRequest;
typedef struct {
  mach_msg_header_t head;
  mach_msg_body_t body;
  mach_msg_port_descriptor_t thread, task;
  NDR_record_t ndr;
  exception_type_t exception;
  mach_msg_type_number_t ncode;
  int64_t code[2];
} DefaultRequest;
typedef struct {
  mach_msg_header_t head;
  mach_msg_body_t body;
  mach_msg_port_descriptor_t thread, task;
  NDR_record_t ndr;
  exception_type_t exception;
  mach_msg_type_number_t ncode;
  int64_t code[2];
  int flavor;
  mach_msg_type_number_t count;
  natural_t state[614];
} IdentityRequest;
typedef struct {
  mach_msg_header_t head;
  NDR_record_t ndr;
  kern_return_t ret;
  int flavor;
  mach_msg_type_number_t count;
  natural_t state[614];
} Reply;
#pragma pack(pop)

// Past the faulting instruction, with a mark in x0.
static void step(arm_thread_state64_t* ts) {
  uint64_t pc = (uint64_t)arm_thread_state64_get_pc(*ts) + 4;
  arm_thread_state64_set_pc_fptr(*ts, ptrauth_sign_unauthenticated((void*)pc, ptrauth_key_function_pointer, 0));
  ts->__x[0] = 0x1234;
}

static void* serve(void* arg) {
  (void)arg;
  for (;;) {
    union { StateRequest state; DefaultRequest plain; IdentityRequest both; char room[4096]; } in;
    memset(&in, 0, sizeof in);
    if (mach_msg(&in.state.head, MACH_RCV_MSG, 0, sizeof in, port, 0, 0) != KERN_SUCCESS) continue;
    Reply out;
    memset(&out, 0, sizeof out);
    out.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(in.state.head.msgh_bits), 0);
    out.head.msgh_remote_port = in.state.head.msgh_remote_port;
    out.head.msgh_id = in.state.head.msgh_id + 100;
    out.ndr = NDR_record;
    last_id = in.state.head.msgh_id;
    if (in.state.head.msgh_id == 2406) {  // mach_exception_raise_state
      last_exception = in.state.exception;
      last_code[0] = in.state.code[0];
      last_code[1] = in.state.code[1];
      out.ret = refuse ? KERN_FAILURE : KERN_SUCCESS;
      out.flavor = in.state.flavor;
      out.count = in.state.count;
      memcpy(out.state, in.state.state, 4 * in.state.count);
      if (in.state.flavor == ARM_THREAD_STATE64 && in.state.count == ARM_THREAD_STATE64_COUNT)
        step((arm_thread_state64_t*)out.state);
      out.head.msgh_size = (mach_msg_size_t)(sizeof out - sizeof out.state + 4 * out.count);
    } else if (in.state.head.msgh_id == 2405) {  // mach_exception_raise
      last_exception = in.plain.exception;
      last_code[0] = in.plain.code[0];
      last_code[1] = in.plain.code[1];
      arm_thread_state64_t ts;
      mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
      kern_return_t kr = thread_get_state(in.plain.thread.name, ARM_THREAD_STATE64, (thread_state_t)&ts, &n);
      if (kr == KERN_SUCCESS) {
        step(&ts);
        kr = thread_set_state(in.plain.thread.name, ARM_THREAD_STATE64, (thread_state_t)&ts, n);
      }
      out.ret = kr;
      out.head.msgh_size = sizeof out.head + sizeof out.ndr + sizeof out.ret;
      mach_port_deallocate(mach_task_self(), in.plain.thread.name);
      mach_port_deallocate(mach_task_self(), in.plain.task.name);
    } else if (in.state.head.msgh_id == 2407) {  // mach_exception_raise_state_identity
      last_exception = in.both.exception;
      last_code[0] = in.both.code[0];
      last_code[1] = in.both.code[1];
      out.ret = refuse_thread ? KERN_FAILURE : KERN_SUCCESS;
      out.flavor = in.both.flavor;
      out.count = in.both.count;
      memcpy(out.state, in.both.state, 4 * in.both.count);
      if (in.both.flavor == ARM_THREAD_STATE64 && in.both.count == ARM_THREAD_STATE64_COUNT)
        step((arm_thread_state64_t*)out.state);
      out.head.msgh_size = (mach_msg_size_t)(sizeof out - sizeof out.state + 4 * out.count);
      mach_port_deallocate(mach_task_self(), in.both.thread.name);
      mach_port_deallocate(mach_task_self(), in.both.task.name);
    } else {
      out.ret = KERN_FAILURE;
      out.head.msgh_size = sizeof out.head + sizeof out.ndr + sizeof out.ret;
    }
    if (ids_seen < 8) ids[ids_seen++] = in.state.head.msgh_id;
    ++seen;
    mach_msg(&out.head, MACH_SEND_MSG, out.head.msgh_size, 0, MACH_PORT_NULL, 0, 0);
  }
  return NULL;
}

__attribute__((noinline)) static uint64_t peek(uint64_t address) {
  register uint64_t x0 __asm__("x0") = address;
  __asm__ volatile("ldr x0, [x0]" : "+r"(x0));
  return x0;
}

__attribute__((noinline)) static uint64_t trap(void) {
  register uint64_t x0 __asm__("x0") = 7;
  __asm__ volatile("brk #0x11" : "+r"(x0));
  return x0;
}

int main(void) {
  mach_port_t self = mach_task_self();
  const exception_mask_t mask = EXC_MASK_BAD_ACCESS | EXC_MASK_BREAKPOINT;
  check(mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &port) == KERN_SUCCESS &&
        mach_port_insert_right(self, port, port, MACH_MSG_TYPE_MAKE_SEND) == KERN_SUCCESS, "a port");
  pthread_t t;
  pthread_create(&t, NULL, serve, NULL);

  check(task_set_exception_ports(self, mask, port, (exception_behavior_t)(EXCEPTION_STATE | MACH_EXCEPTION_CODES),
                                 ARM_THREAD_STATE64) == KERN_SUCCESS, "task_set_exception_ports");
  uint64_t v = peek(0x10);
  printf("bad access: id %d exception %d codes %lld %#llx, x0 %#llx\n", last_id, last_exception,
         (long long)last_code[0], (long long)last_code[1], (unsigned long long)v);
  check(seen == 1 && last_id == 2406 && last_exception == EXC_BAD_ACCESS, "the read is EXC_BAD_ACCESS, as a state message");
  check(last_code[0] == KERN_INVALID_ADDRESS && last_code[1] == 0x10, "with KERN_INVALID_ADDRESS and the address");
  check(v == 0x1234, "the thread goes on with the handler's state");
  v = trap();
  printf("brk: exception %d code %lld, x0 %#llx\n", last_exception, (long long)last_code[0], (unsigned long long)v);
  check(seen == 2 && last_exception == EXC_BREAKPOINT && last_code[0] == 1 /*EXC_ARM_BREAKPOINT*/, "brk is EXC_BREAKPOINT");
  check(v == 0x1234, "and is stepped over");

  exception_mask_t masks[EXC_TYPES_COUNT];
  mach_port_t ports[EXC_TYPES_COUNT];
  exception_behavior_t behaviors[EXC_TYPES_COUNT];
  thread_state_flavor_t flavors[EXC_TYPES_COUNT];
  mach_msg_type_number_t n = EXC_TYPES_COUNT;
  check(task_get_exception_ports(self, mask, masks, &n, ports, behaviors, flavors) == KERN_SUCCESS, "task_get_exception_ports");
  printf("handlers: %u, mask %#x port %s behavior %#x flavor %d\n", n, n ? masks[0] : 0,
         n && ports[0] == port ? "ours" : "other", n ? (unsigned)behaviors[0] : 0, n ? flavors[0] : 0);
  check(n == 1 && masks[0] == mask && ports[0] == port &&
        behaviors[0] == (exception_behavior_t)(EXCEPTION_STATE | MACH_EXCEPTION_CODES) && flavors[0] == ARM_THREAD_STATE64,
        "both types are one entry, with what was set");

  check(task_set_exception_ports(self, mask, port, (exception_behavior_t)(EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES),
                                 THREAD_STATE_NONE) == KERN_SUCCESS, "task_set_exception_ports, EXCEPTION_DEFAULT");
  v = peek(0x20);
  printf("default: id %d exception %d codes %lld %#llx, x0 %#llx\n", last_id, last_exception,
         (long long)last_code[0], (long long)last_code[1], (unsigned long long)v);
  check(seen == 3 && last_id == 2405 && last_code[1] == 0x20, "EXCEPTION_DEFAULT: the message with the thread and the task");
  check(v == 0x1234, "thread_get_state and thread_set_state of the waiting thread");

  check(task_set_exception_ports(self, mask, port, (exception_behavior_t)(EXCEPTION_STATE | MACH_EXCEPTION_CODES),
                                 ARM_THREAD_STATE64) == KERN_SUCCESS, "the state handler again");
  // The thread's own handler is asked before the task's (told apart here by its behavior,
  // EXCEPTION_STATE_IDENTITY, message 2407), and the task's is asked where it refuses.
  mach_port_t me = mach_thread_self();
  check(thread_set_exception_ports(me, mask, port, (exception_behavior_t)(EXCEPTION_STATE_IDENTITY | MACH_EXCEPTION_CODES),
                                   ARM_THREAD_STATE64) == KERN_SUCCESS, "thread_set_exception_ports");
  ids_seen = 0;
  v = peek(0x40);
  printf("thread handler: ids %d, x0 %#llx\n", ids[0], (unsigned long long)v);
  check(ids_seen == 1 && ids[0] == 2407 && last_code[1] == 0x40 && v == 0x1234, "the thread's own handler takes it");
  n = EXC_TYPES_COUNT;
  check(thread_get_exception_ports(me, mask, masks, &n, ports, behaviors, flavors) == KERN_SUCCESS && n == 1 &&
        masks[0] == mask && ports[0] == port &&
        behaviors[0] == (exception_behavior_t)(EXCEPTION_STATE_IDENTITY | MACH_EXCEPTION_CODES), "thread_get_exception_ports");
  refuse_thread = 1;
  ids_seen = 0;
  v = peek(0x50);
  printf("thread handler refuses: ids %d %d, x0 %#llx\n", ids[0], ids[1], (unsigned long long)v);
  check(ids_seen == 2 && ids[0] == 2407 && ids[1] == 2406 && v == 0x1234, "refused by the thread's, it goes to the task's");
  check(thread_set_exception_ports(me, mask, MACH_PORT_NULL, EXCEPTION_DEFAULT, THREAD_STATE_NONE) == KERN_SUCCESS, "no thread handler");
  ids_seen = 0;
  v = peek(0x60);
  check(ids_seen == 1 && ids[0] == 2406 && v == 0x1234, "and the task's alone again");
  seen = 3;

  refuse = 1;
  fflush(stdout);
  pid_t child = fork();
  if (child == 0) {
    peek(0x30);
    _exit(3);  // the refused exception did not end it
  }
  int status = 0;
  check(waitpid(child, &status, 0) == child, "waitpid");
  printf("child: %s %d, exception seen at %#llx\n", WIFSIGNALED(status) ? "signal" : "exit",
         WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status), (long long)last_code[1]);
  check(seen == 4 && last_code[1] == 0x30, "the child's exception comes to the handler it inherited");
  check(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "refused, it is SIGSEGV");

  check(task_set_exception_ports(self, mask, MACH_PORT_NULL, EXCEPTION_DEFAULT, THREAD_STATE_NONE) == KERN_SUCCESS, "no handler");
  n = EXC_TYPES_COUNT;
  check(task_get_exception_ports(self, mask, masks, &n, ports, behaviors, flavors) == KERN_SUCCESS && n == 1 &&
        masks[0] == mask && ports[0] == MACH_PORT_NULL, "none is left: one entry with no port");
  if (!failed) printf("done\n");
  return failed;
}
