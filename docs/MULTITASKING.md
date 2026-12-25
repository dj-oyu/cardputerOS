# Background processes and services (design)

Status: **Phase 1 implemented** (2026-12-21): priority inheritance, `cz_thread_set_prio`, processes
(`include/cz/proc.h`, `kernel/core/proc.c`) and shell jobs (`services/shell/sh_jobs.c`). Phases 2-4
are design only. The document records the decisions taken before the work started, so the phases
can be built and reviewed one at a time; where Phase 1 came out differently from the plan, the
section says so ("As built").

## Why

A TypeScript runtime is coming: QuickJS, with the Node-compatible API surface of the existing cz-js
port. Once it is here, people will want programs that keep running with no screen: HTTP servers,
bots, sync jobs, sensors that post somewhere. Today the OS can run threads, but it cannot:

* run a shell command in the background (`cmd &`);
* list, stop or kill such a program (`ps` lists threads, not programs);
* free what a stopped program had open (sockets, files, timers, memory);
* start a program at boot, restart it when it fails, keep its log, or wait for the network first.

This document adds two layers: a **process layer** (`cz_proc`) on top of the existing threads, and a
small **service manager** (`svc`) on top of processes. It also fixes the order of the work that
follows: async network I/O, the event loop, then QuickJS.

## Scope

In scope:

* headless, resident programs (services and background jobs) written in C, shell commands, Python
  scripts and, later, JS/TS;
* start, stop, kill, status, logs, autostart, restart on failure;
* resource accounting per process (CPU time, wakeups, memory, handles).

Not in scope:

* **Background UI apps.** An app with a screen keeps the current model: it is in front or it quits.
  A UI that needs a long-running part talks to a service.
* **A permission model.** Every process can do everything; there is one user.
* **Preemption.** The scheduler stays cooperative.
* **Separate address spaces.** There is one address space, so a crash in C still panics the OS.
* **`child_process` / `worker_threads`** in the JS runtime.
* The parts of systemd beyond service management: dependency graphs, targets, D-Bus, cgroups and
  socket activation (socket activation may come later, see "Open questions").

## What the kernel already has

> As it was before Phase 1, when this design was written. Since then: `cz_thread_set_prio` and priority inheritance,
> processes, shell job control, ageing in the ready queues, and from upstream ELF apps with permissions in address
> spaces of their own, whose code is preempted. [modules/kernel.md](modules/kernel.md) describes the kernel of today.

These facts constrain the design (see `include/cz/kernel.h`, `kernel/core/sched.c`):

* **Scheduling.** One core, cooperative threads, four priorities (`CZ_PRIO_LOW`, `NORMAL`, `HIGH`,
  `REALTIME`). `cz_yield()` switches only to a thread of equal or higher priority. There is no way
  to change a thread's priority after it is created, and no way to kill a thread.
* **Mutexes.** `cz_mutex_t` is recursive with FIFO hand-off. It has **no priority inheritance**.
* **Waiting.** Wait queues, semaphores and software timers (callbacks run in the `timer` thread).
  The idle thread does WFI; with nothing runnable the CPU sleeps until the next deadline (tickless).
* **One global VFS lock.** `fs/vfs.c` holds `vfs_lock` across SD I/O. `settings`, `diag` and
  `tailscale` already run at `CZ_PRIO_LOW`.
* **Sockets.** `cz_sock_set_notify(sock, cz_sem_t *)` lets one thread wait on many sockets with one
  semaphore. But `cz_sock_write` blocks until everything is queued, and `cz_tcp_connect` and
  `cz_dns_resolve` block too. Closing a socket wakes its waiters. lwIP limits: 32 TCP PCBs,
  8 listeners, 12 UDP PCBs, 16 KiB window and send buffer.
* **Shell.** One state per tty. Long commands poll `cz_shell_interrupted(tty)` (15 call sites).
  There is no `&`, no pipes and no job control.
* **Python.** One MicroPython interpreter at a time (global state). Its VM hook yields every 5 ms.
* **UI apps.** At most 4 contexts. HOME asks the foreground app to quit; one that does not quit within
  3 s is detached.
* **Power.** Services keep running while the display sleeps; there is no suspend-to-RAM.
  `cz_pm_hold(CZ_PM_HOLD_CPU)` keeps the CPU from sleeping. There is no battery-change notification
  yet (`cz_battery_info()` is read on demand). The network has none either: the only way to wait
  for an address is the blocking `cz_net_wait_ip(timeout_ms)`.

## Overview

```
  svc (service manager)          unit files in /sd/system/services/*.ini, built-in C services
    │ start / stop / restart / logs
  cz_proc (process layer)        PID, parent, handles, exit code, signals, accounting
    │ one or more threads per process
  scheduler (unchanged model)    cooperative threads + set_prio + mutex priority inheritance
```

* A **process** is a container: it owns threads, handles, a log and an exit code. It is not an
  address space and not a security boundary.
* A **service** is a process that `svc` started from a unit file (or a built-in C service that
  registered with `svc`).
* A **background job** is a process that the shell started with `&`.

## Phase 1: kernel changes

### Changing priorities

```c
/* include/cz/kernel.h (additive) */
void cz_thread_set_prio(cz_thread_t *t, int prio);   /* thread context; requeues a ready thread */
int  cz_thread_get_prio(cz_thread_t *t);             /* effective priority (may be boosted)   */
```

`struct cz_thread` gets `base_prio` next to `prio`. `prio` becomes the effective priority (base or
boosted).

### Mutex priority inheritance

This is required before services can run at `LOW`. Here is how the system fails without it:

1. A LOW service takes `vfs_lock` to write a log line and starts an SD transfer.
2. A NORMAL foreground thread becomes ready and does CPU-bound work (a 3D view, a decoder).
   The LOW service cannot run again, so it cannot finish and release the lock.
3. The HIGH music player needs the next block of the MP3 file, blocks on `vfs_lock`, and the audio
   underruns. It waits as long as the NORMAL thread keeps the CPU.

Rule: when a thread blocks on a mutex whose owner has a lower effective priority, the owner is
boosted to the waiter's priority. If the owner is itself blocked on another mutex, the boost follows
that chain (bounded depth, 8). On unlock, the thread's priority drops to the highest priority still
waiting on any mutex it holds, or else to `base_prio`.

* Each thread keeps a short list of the mutexes it owns (intrusive, through `cz_mutex_t`). This is
  needed to recompute the priority on unlock.
* `cz_mutex_t` gets a `next_owned` link. A zero-initialised mutex stays valid, and
  `CZ_MUTEX_INIT` keeps its shape.
* Semaphores and wait queues have no owner, so they get no inheritance. A resource that a LOW thread
  can hold while a high-priority thread waits for it must use a mutex.

### Processes (`cz_proc`)

Header `include/cz/proc.h` (the reference: read it for the exact contract), code in
`kernel/core/proc.c`. In short:

```c
typedef int cz_pid_t;                 /* 1..32767, reused after wrap; 0 = kernel                */
typedef int (*cz_proc_main_fn)(void *arg);   /* return value = exit code                       */

typedef struct {
    const char     *name;             /* shown by ps -p                                          */
    cz_proc_main_fn main;
    void           *arg;
    int             prio;             /* main thread's priority                                  */
    size_t          stack_size;       /* 0 = CZ_STACK_DEFAULT                                    */
    size_t          mem_limit;        /* bytes of tracked memory; 0 = none                       */
    u32             flags;            /* CZ_PROC_F_AUTOREAP: no zombie                           */
} cz_proc_spec_t;

cz_pid_t   cz_proc_spawn(const cz_proc_spec_t *spec);
cz_proc_t *cz_proc_self(void);                 cz_pid_t cz_proc_getpid(void);
void       cz_proc_exit(int code);             /* noreturn */
int        cz_proc_kill(cz_pid_t pid, int sig);                  /* CZ_SIGINT / TERM / KILL  */
int        cz_proc_wait(cz_pid_t pid, int *status, int timeout_ms);  /* reaps                */
bool       cz_proc_stopping(void);
bool       cz_proc_sleep_ms(u32 ms);           /* true: woken because asked to stop          */
void       cz_proc_set_notify(cz_sem_t *sem);  /* posted on every signal (event loops)       */
int        cz_proc_list(cz_proc_info_t *out, int max);  int cz_proc_info(cz_pid_t, cz_proc_info_t *);

int   cz_handle_add(const cz_handle_ops_t *ops, void *obj);   /* small int >= 0               */
void *cz_handle_get(int h, const cz_handle_ops_t *ops);
void *cz_handle_take(int h, const cz_handle_ops_t *ops);      /* remove without closing       */
int   cz_proc_atexit(void (*fn)(void *arg), void *arg);
void *cz_proc_malloc(size_t n);  /* + realloc, free, usable_size                      */
```

As built: the spec has no argv, tty or cwd. Those belong to the shell (its job copies them into the
job's own session), so `main` takes one `void *` and the process layer does not depend on the
shell. Exiting is `cz_proc_exit` or returning from `main`.

**Threads belong to processes.** `struct cz_thread` gets a `proc` pointer. `cz_proc_thread_create`
makes a helper thread in the caller's process, at most at the caller's priority. Threads of
`cz_thread_create` belong to PID 0 (`kernel`), whoever makes them: drivers and services start their
workers on the first use, and such a worker must not stay in the background job that happened to be first.

**Life cycle.**

```
  starting ──► running ──► stopping ──► exited (zombie) ──► reaped
                  │                          ▲
                  └────── main returns ──────┘
```

* A process exits when its main thread returns or calls `cz_proc_exit(code)`, and all its other
  threads have exited.
* On exit, the cleanup runs on the process's own main thread, before that thread ends: atexit
  functions in reverse order, then every open handle in reverse order, then the tracked memory. The
  owner thread does the cleanup because no other thread can know whether the owner is still using
  an object.
* The parent reaps it with `cz_proc_wait`. If the parent has exited, `svc` adopts the orphan and
  reaps it. Zombies keep only the exit code, the name and the counters.

**Signals** are flags plus a wake-up, not asynchronous interrupts:

| Signal | Meaning | Delivery |
|---|---|---|
| `CZ_SIGINT` | Ctrl+C on the process's tty | sets the pending bit and wakes the event loop (Phase 3) |
| `CZ_SIGTERM` | stop requested (`kill`, `svc stop`, shutdown) | same; `cz_proc_stopping()` becomes true |
| `CZ_SIGKILL` | stop now | sets `kill` and wakes; the JS interrupt handler aborts the script; C code sees `cz_proc_stopping()` |

* `cz_shell_interrupted(tty)` also returns true when the current process has `INT`, `TERM` or `KILL`
  pending. All 15 existing call sites then stop a background command without changes.
* **No forced kill.** A thread that never checks the flag cannot be destroyed safely: it may hold
  a lock, be in the middle of a DMA transfer, or be inside lwIP. After `KILL` plus a grace time
  (default 5 s) the process is shown as `unresponsive` in `ps` and `svc status`. Nothing is freed
  and the PID stays in use until the thread exits. A reboot is the only fix, which is the same
  guarantee the OS gives today.

**Memory.** C code keeps calling `cz_malloc`/`malloc`, and those allocations are not tracked per
process (that would need a header on every block). What is tracked:

* allocations made through `cz_proc_malloc` / `cz_proc_free`, which the JS runtime uses for its whole
  heap (`JS_NewRuntime2` with custom allocator functions) and MicroPython uses for its GC heap;
* the stacks of the process's threads.

`mem_limit` applies to the tracked memory. An allocation over the limit fails; it never panics.

**Limits.** At most 32 processes, and 64 handles per process. Both are compile-time constants.
Spawning past them fails with `-CZ_ENOMEM`.

### Shell: background jobs

| Command | What |
|---|---|
| `cmd args &` | runs `cmd` in a new process and prints `[N] PID` |
| `jobs` | the jobs of this session (`-a`: of every session) |
| `ps` | gets a `PID` column; `ps -p` lists processes instead of threads |
| `kill [-INT\|-TERM\|-KILL] PID` | sends a signal (default `TERM`) |
| `wait [PID\|%N]` | waits for jobs and returns the last exit code as `$?` |
| `logs PID\|%N` | prints the job's output buffer |

A background job gets a **virtual tty**:

* stdin is at EOF;
* output goes to a capped ring buffer (16 KiB, oldest bytes dropped), which `logs` reads;
* `cz_tty_size` reports 80x24;
* the cwd and shell variables are copied, so changes on the original tty do not affect the job.

The job belongs to the session that started it and ends with it, unless it was started with `nohup` or given to
`disown`. The job control itself (`fg`, `bg`, Ctrl+Z, whole lists as one job) is described in
[modules/shell.md](modules/shell.md).

Some commands need the screen or a single global instance (for example `python` while another
interpreter runs). They fail as they do today, with "busy". An interactive command in the
background reads end of file and ends. As built: the planned `CZ_SHELL_CMD_EX` flag to refuse `&`
was not needed, so it was not added.

### Phase 1 done when

As built, each criterion and the test that covers it:

| Criterion | Test | Result (QEMU, 2026-12-21) |
|---|---|---|
| inversion test fails without, passes with inheritance | self test `test_prio_inherit` | HIGH waits 400 ms with inheritance turned off (fails), 18 ms with it |
| no leaks from `&` + `kill` | self test `test_proc` (240 spawn/kill/wait with threads, handles, atexit, tracked memory) and `proc.leak` (100 shell jobs) | heap unchanged; no process threads left |
| a `nohup` job survives its SSH session | `proc.ssh-detach` (the guest's own SSH client over loopback) | 8 of 8 `top` frames logged after the session closed |
| idle wakeups unchanged | `proc.idle` (job blocked in `sleep`) | 102.4/s without and with the job (the emulator's 10 ms PV poll); the job's own wakeups 0 |

On the device (2026-12-21, `v3dbench run`, 5 scenes of 30 frames, fps):

| Build | Lit Cube | 3x3 Grid | Torus | Stress Torus | QPU Raytrace |
|---|---|---|---|---|---|
| before Phase 1 | 244.4 | 230.0 | 195.2 | 152.9 | 246.3 |
| Phase 1, no job | 244.4 | 230.0 | 195.2 | 152.9 | 246.3 |
| Phase 1, job `sleep 1000 &` | 244.3 | 230.0 | 195.1 | 152.9 | 246.3 |
| Phase 1 first build, job `python -c "while True: pass" &` | 11.0 | 11.0 | 11.0 | 10.9 | 11.1 |
| Phase 1, same busy job (as built) | 246.1 | 237.1 | 213.6 | 180.8 | 247.3 |

The first build ran the busy job's interpreter at NORMAL: `python` creates its interpreter thread
at a fixed `CZ_PRIO_NORMAL`, so the LOW job had a NORMAL thread, and every `cz_yield` of the
benchmark (it polls the V3D with `cz_yield` and 1 ms sleeps) handed it a 5 ms slice. Two changes
fixed it: a thread created inside a process is capped at its creator's base priority (self test
`test_proc`), and the MicroPython VM hook yields as soon as `cz_should_yield()` sees a
higher-priority thread ready (that alone gave 13 fps: the cap is what matters). With the busy job
the benchmark is faster than idle. The CPU never reaches WFI, so the 1 ms sleeps of the V3D wait
end sooner; an interrupt-driven V3D wait would remove that difference. Timer wakeups/s on the device
stayed about 2 with and without an idle job.

The plan said 1000 iterations and a job blocked on a socket. The tests use 240 processes and 100 shell
jobs (each shell line costs QEMU time), and a job blocked in `sleep`. A job blocked on a socket was
not measured. A socket read waits on the socket's own wait queue, which a kill does not wake, so
such a command stops at its next `cz_shell_interrupted` check, after its read timeout. Phase 3
(`cz_proc_set_notify` + the event loop) is where a kill wakes socket waits directly.

The original criteria:

* A priority-inversion test (LOW holds a mutex, NORMAL spins, HIGH waits) fails before the change
  and passes after it. It goes in the kernel self test (`CZ_SELFTEST`).
* A loop of 1000 `cmd &` + `kill` leaks no memory (`free`), handles, sockets (`cz_net_stats`) or
  threads.
* A job started over SSH with `nohup` keeps running after the SSH session closes, and `logs` shows its output.
* Idle wakeups/s (`power`) are the same as before with no job running, and with one job blocked on
  a socket.
* The `tools/build.py --strict` build and the integration tests pass.

## Talking to a service: ports

Built on 2026-12-21, before `svc`: a service without a screen and the app that shows it talk through a named
message port (`include/cz/port.h`, [modules/kernel.md](modules/kernel.md)). The service publishes its state and
answers calls; the app watches and calls. A port closes with its process, so a restart by `svc` needs
nothing special: clients get `-CZ_ECLOSED` and use `cz_port_wait()` for the new one.

## Phase 2: the service manager (`svc`)

`svc` is a service in `services/svc/`. One LOW thread does all the work in an event loop. It starts
units, reaps processes, runs restart timers, and reacts to network and power changes.

### Unit files

One file per service in `/sd/system/services/<name>.ini`, in the same key=value format as
`settings.ini`:

```ini
# /sd/system/services/bot.ini
description=Chat bot
exec=js /sd/apps/bot/main.ts
enabled=1
wait=network
restart=on-failure
memory_mb=32
```

| Key | Values | Default | Meaning |
|---|---|---|---|
| `exec` | a shell command line | — | what to run: any `CZ_SHELL_CMD` (`js`, `python`, …), run in a new process |
| `enabled` | `0` / `1` | `0` | start at boot |
| `wait` | `none` / `network` / `time` | `none` | start only once there is an IP address (`network`) or the wall clock is set by SNTP or the RTC (`time`) |
| `restart` | `no` / `on-failure` / `always` | `on-failure` | restart when the process exits (`on-failure`: exit code ≠ 0 or killed) |
| `restart_delay_s` | number | `1` | first delay; doubles on each failure, up to 60 s |
| `restart_max` | number | `5` | failures within 10 min before the service is marked `failed` and no longer restarted |
| `memory_mb` | number | `0` (none) | `mem_limit` of the process |
| `prio` | `low` / `normal` | `low` | priority of the main thread |
| `stop_timeout_s` | number | `5` | time between `TERM` and `KILL` |
| `log_kb` | number | `16` | size of the RAM log ring |
| `log` | `ram` / `file` | `ram` | `file` also appends to `/sd/system/logs/svc-<name>.log` |
| `power` | `any` / `charging` | `any` | run only while USB power is present |
| `min_battery` | 0-100 | `0` | stop below this charge level, start again 5 points above it |
| `cwd` | path | the unit file's directory | working directory |

Unknown keys are kept, and `svc status` reports them, so a typo is visible.

### States

```
 disabled ─► waiting (for network / time / power) ─► starting ─► running
                ▲                                                  │ exits
                │                                                  ▼
                └──── backoff (restart timer) ◄─────────── exited / failed
```

* `failed`: the restart limit was reached. `svc start NAME` clears it.
* When a service enters `failed`, the status bar shows a notice and the log keeps the last output.

### Commands

| Command | What |
|---|---|
| `svc` / `svc list` | every unit: state, PID, uptime, restarts, memory, CPU %, wakeups/s |
| `svc status NAME` | the same for one unit, plus the last 10 log lines and any unknown keys |
| `svc start\|stop\|restart NAME` | run now / `TERM` then `KILL` / both |
| `svc enable\|disable NAME` | set `enabled=` in the unit file |
| `svc logs NAME [-f]` | the RAM log; `-f` follows it until Ctrl+C |
| `svc reload` | read the unit files again (a running service keeps running until it is restarted) |

### Built-in C services

`sshd`, the music player and `tailscale` are **not migrated**. Moving them into processes gains
little: a crash in C still panics the OS, and they already start and stop cleanly. Each one
registers with `svc` instead:

```c
/* include/cz/svc.h */
typedef struct {
    const char *name;
    int  (*start)(void);
    int  (*stop)(void);
    int  (*status)(char *buf, size_t len);   /* one line for svc list */
} cz_svc_builtin_t;
#define CZ_SVC_BUILTIN(name, start, stop, status)  /* linker section, like CZ_SHELL_CMD */
```

* Their autostart stays where it is (their existing settings keys). `svc` only shows and controls
  them.
* At start, `svc` gives each one a PID and moves its threads under it, so `ps`, `svc list` and the
  per-process wakeup counts include them.
* `restart=` does not apply to them: when one of them fails, the OS panics anyway.

### Power and wakeups

* `svc` itself must cost nothing when idle. It sleeps on one semaphore and wakes only for a process
  exit, a restart timer, a network up/down or a power event. It does not poll.
* `wait=network` needs a **network up/down notification**, which does not exist yet (only the
  blocking `cz_net_wait_ip`). It is added to `net/core` (additive: a `cz_sem_t` posted on address
  gained or lost, like `cz_sock_set_notify`), from the DHCP and link callbacks that already run.
* `power=` and `min_battery=` need a **battery change notification**, which does not exist yet. It
  will be added to the power service; it must come from the gauge reads the status bar already
  makes, not from a new periodic timer.
* `svc list` shows each process's wakeups/s (the sum of `timer_wakes` of its threads), so a service
  that drains the battery is easy to find.
* Services keep running while the display sleeps, as today. `svc` takes no `cz_pm_hold`.

### Phase 2 done when

* Boot starts the enabled units after the SD card is mounted. A `wait=network` unit starts after
  DHCP; check this in the emulator with `--net` and `ap_down`.
* A unit whose program exits with code 1 is restarted with the backoff, then ends `failed`.
* `svc stop` on a program that ignores `TERM` ends it with `KILL` after `stop_timeout_s`. A program
  that ignores both is shown as `unresponsive`.
* Idle wakeups/s are unchanged with `svc` running and no unit, and with one idle unit.

## Phase 3: event loop and asynchronous I/O

A process handles its I/O with **one thread and an event loop**, as Node does. The process does not
get a thread per connection. This is what keeps an idle server at zero wakeups and lets `kill` work:
one thread waits on one semaphore, and a signal wakes it.

### The loop (`cz_evloop`, `include/cz/evloop.h`)

The loop is a C library that C services can use too, and the JS runtime is built on it. Each
process has at most one loop, owned by its main thread.

```
for (;;) {
    run expired timers                        (min-heap, ms deadlines)
    run I/O completions                       (sockets ready, worker results)
    run immediates                            (setImmediate)
    run close callbacks
    if no handle is referenced and no callback is pending: exit
    cz_sem_wait(&loop->wake, ms until the next timer, or forever)
}
```

* Every event source posts the same semaphore: socket notify, worker completions, signals and timers
  in other threads.
* Timers are kept inside the loop, not as `cz_timer_t`, so an idle loop with no timers never wakes.
* JS jobs: after every callback the runtime runs `process.nextTick` callbacks, then the Promise
  jobs (`JS_ExecutePendingJob`), as Node does.
* **Time slices.** A callback that runs for a long time must yield. The QuickJS interrupt handler
  checks the time, calls `cz_yield()` after 5 ms, and returns "abort" when `KILL` is pending.
  Native builtins that run long without calling the handler (a large `JSON.parse`, a regex) are
  measured in Phase 4 and get their own yield points if needed.

### New non-blocking network calls (`include/cz/net.h`, additive)

| Call | Today | New |
|---|---|---|
| write | `cz_sock_write` blocks until everything is queued | `cz_sock_write_nb(s, buf, n)` queues what fits and returns the count or `-CZ_EAGAIN`; notify fires when send space frees up |
| connect | `cz_tcp_connect` blocks | `cz_tcp_connect_start(ip, port, &s)` returns at once; notify fires on connect or error; `cz_sock_error(s)` tells which |
| DNS | `cz_dns_resolve` blocks | `cz_dns_resolve_start(host, sem, &req)` + `cz_dns_result(req, &ip)` |
| accept, read | already work with `cz_sock_set_notify` + timeout 0 | unchanged |

The blocking calls stay. They become thin wrappers over the new ones.

### Worker pool for blocking work

* **Who uses it.** File I/O (the VFS and FatFs are blocking and share one global lock), and CPU-heavy
  crypto that cannot yield (RSA key generation, for example). These go to a shared pool of 2 threads
  (`CZ_PRIO_LOW`, not per process).
* **Completion.** A request carries a callback for the owner's loop. The worker does the work,
  queues the result on the loop and posts its semaphore.
* **When the owner exits first.** Each request holds a reference to the loop. If the owner exited
  meanwhile, the worker frees the result. A blocking call cannot be cancelled once it has started.
* **File work.** File operations from one process run in order, one at a time. This keeps
  `fs.writeFile` followed by `fs.readFile` correct.

### Phase 3 done when

* An echo server written in C on `cz_evloop` serves 20 connections in one thread, and the test
  `kill`s it while the connections are open; every socket and timer is released.
* With the server idle, wakeups/s are the same as with no server.
* A slow reader does not block the server (it does today: `cz_sock_write` blocks).
* Host tests cover the timer heap and the loop's ordering (`tests/host/evloop/`); QEMU covers the
  sockets.

## Phase 4: the JS runtime (cz-js port)

The port source is cz-js in `Cardputer-Zero/cardputer-zero-llrt`. It is written in Rust:
rquickjs 0.14, rustls + ring, ureq, and no Tokio. Its JS API surface is what we keep:

* the Node modules `node:http`, `https`, `tls`, `fs` (including `fs/promises`), `path`, `os`,
  `process`, `crypto`, `buffer` and `url`;
* `fetch`, `WebSocket`, Web Crypto and timers;
* the `cardputer:*` modules.

Its I/O layer does not fit this OS and is **rewritten event-driven**:

| cz-js today | Problem here | Replacement |
|---|---|---|
| HTTP server: an accept thread plus a thread per connection | threads cannot be killed; a stack per connection | listen socket + per-connection state machines on `cz_evloop` |
| `fetch`: one worker thread per request, up to 16 | same | async DNS + connect + rustls in buffer mode on the loop |
| 5 ms poll/sleep loops (accept, event-loop idle) | 200 wakeups/s each when idle | wait on the loop semaphore |
| detached threads that rely on process exit to end | no process exit cleans them up here | everything is a handle in the process |
| Rust `std` (thread, net, poll, signal, mmap) | not available (freestanding C11 OS) | `cz_*` calls through a small Rust platform layer |

Mapping to this design:

| JS | Built on |
|---|---|
| `setTimeout` / `setInterval` / `setImmediate` | loop timers / immediates |
| `net` / `http.createServer` / `tls` | `cz_tcp_listen` + notify, `cz_sock_write_nb`, rustls buffers |
| `fetch`, `WebSocket` | `cz_dns_resolve_start`, `cz_tcp_connect_start`, rustls |
| `fs` callbacks and promises | worker pool |
| `fs.*Sync` | direct blocking calls (allowed; they block only this process's thread) |
| `process.on('SIGINT' / 'SIGTERM')` | signal events from `cz_proc` |
| `process.exit(code)` | `cz_proc_exit` after the close callbacks |
| `process.memoryUsage()` | tracked memory of the process |

The shell command `js FILE` runs a script in the foreground. `js FILE &` and `exec=js FILE` in a
unit run it as a background process, and each process has its own `JSRuntime`. Unlike MicroPython,
QuickJS has no global state, so several scripts can run at the same time.

### Phase 4 done when

* An `http.createServer` "hello" script runs as a `svc` unit and answers `curl` through the
  emulator's port forward.
* With 4 such units idle, wakeups/s are unchanged.
* `svc stop` ends a script stuck in `while (true) {}` (the interrupt handler, `KILL`).
* A script that allocates past `memory_mb` gets an exception, and the OS keeps running.

## Testing summary

| Phase | Host | QEMU |
|---|---|---|
| 1 | — | self test: priority inversion; integration: `cmd &`/`kill` leak loop, SSH-disconnect survival, idle wakeups |
| 2 | unit-file parser, backoff timing | integration: boot autostart, `wait=network` with `--net` + `ap_down`, restart → `failed`, `TERM`→`KILL` |
| 3 | `tests/host/evloop/` timer heap and ordering | echo server: 20 connections, slow reader, kill while connected, idle wakeups |
| 4 | — | JS HTTP unit + `curl`, `while(true)` kill, memory cap, idle wakeups with 4 units |

On the real device, each phase checks the idle wakeups and the standby current once (standby current
has not been measured on hardware at all yet).

## Open questions

1. **Can rquickjs, rustls and ring build without `std`?** This decides whether Phase 4 keeps the
   Rust code or switches to QuickJS in C with C bindings, keeping cz-js's JS-side modules. Check it
   before Phase 3 ends.
2. **CPU starvation of LOW services.** A LOW service gets no CPU while a NORMAL foreground thread
   keeps running (a 3D view that redraws all the time). Most apps sleep between frames, so this is
   accepted for now. A unit that must keep up sets `prio=normal`. Aging is a possible later fix.
3. **Socket activation.** A service started on its first connection would save memory but needs a
   listen socket handed from `svc` to the process. Postponed until there is a use for it.
4. **Timer units** (cron-like `svc` units). Postponed; a script can use `setInterval`, but that
   keeps the process in memory.
5. **lwIP limits.** 32 TCP PCBs and 8 listeners are shared by the whole OS (SSH, Tailscale and
   services). Raise them only when a real service needs it; each PCB costs RAM.
6. **Battery and network notifications.** Both are needed by Phase 2 (`power=`, `min_battery=`,
   `wait=network`) and exist in neither the power service nor `net/core` yet.
