# Cobblerest

Cobblerest is a small fixed-priority preemptive real-time kernel in dependency-free C11, with a host port that runs it inside an ordinary process on simulated time, a trace recorder, and a rate-monotonic response-time analyser that is checked against the simulator.

[Open the live demo](https://videogameoutlaw.github.io/cobblerest/)

![Cobblestones under a Gantt chart of three tasks](docs/banner.svg)

> Built by Claude Opus 5.5, published as an experiment.

## Features

- **Scheduler** (`src/sched.c`): 32 priorities (0 is the highest), an O(1) ready queue made of a priority bitmap and one intrusive list per priority, round-robin time slicing within a priority, tasks on caller-supplied static stacks, `cr_delay`, absolute `cr_delay_until`, a wraparound-safe 32-bit tick counter, and tickless idle.
- **Mutexes** (`src/mutex.c`): transitive priority inheritance, or the immediate priority ceiling protocol, or neither. Recursive locking, timeouts, refusal (`CR_EDEADLK`) of a lock that would close a cycle of owners, and refusal (`CR_ECEILING`) of a task whose priority is above a mutex's ceiling.
- **Semaphores, queues, event groups** (`src/sync.c`, `src/queue.c`): counting and binary semaphores, message queues with direct hand-off and zero-capacity rendezvous, event groups with any/all waits and clear-on-exit. Every wait takes a timeout; waiters are served by priority, FIFO among equal priorities.
- **Software timers** (`src/timer.c`): one-shot and drift-free periodic timers whose callbacks run in a timer service task.
- **Host port** (`src/port_host.c`): all tasks on one OS thread, switched by a short assembly routine on x86-64 and arm64 (POSIX `ucontext` elsewhere or with `-DCOBBLEREST_UCONTEXT=1`). Time is virtual: nothing depends on the wall clock, so every run is a pure function of its inputs and seed. Simulated interrupts can be scheduled at exact subticks or drawn from a seeded generator.
- **Invariant checker** (`src/check.c`): recomputes the ready bitmap, list membership of every task, wait-list order, timeout-list order, the effective priority of every task from the mutexes it holds, and that the right task is running. With `cfg.checks = 1` it runs after every kernel operation.
- **Trace recorder and analyser** (`src/trace.c`): context switches, readiness, blocking, priority changes, mutex hand-offs, interrupts and job markers, with response times computed offline.
- **Response-time analysis** (`src/sim/rta.c`): the Joseph and Pandya iteration with blocking terms derived from the critical sections in a scenario, the Liu and Layland bound, and a generator of random task sets.
- **Tools**: `cobblerest-sim` runs a scenario file and writes a trace as JSON; `cobblerest-rta` analyses the periodic tasks of the same file; `cobblerest-bench` measures the host port and the schedulability of random task sets.
- **Cortex-M port** (`ports/cortex_m/`): PendSV context switch, SysTick tick and PRIMASK critical sections for ARMv7-M. The kernel, the port and a two-task demo compile without warnings for Cortex-M4 with arm-none-eabi-gcc 16.2 (checked here in freestanding mode against stub C library headers, because the local toolchain has no newlib); the CI job is meant to link the demo image against newlib. It has never been run, on hardware or in an emulator.
- **Browser page** (`web/`): Canvas 2D Gantt charts of recorded traces with blocking, raised priorities and held mutexes, the Pathfinder scenario with and without inheritance side by side, and predicted against observed response times.

## How it works

**Ready queue.** Each priority level has a circular doubly linked list, and bit *p* of a 32-bit word is set exactly when list *p* is non-empty. The next task to run is the head of the list at the lowest set bit, found with a de Bruijn multiplication (no compiler builtins). The running task stays at the head of its list; when its slice ends it moves to the tail, and a task that is preempted keeps its place so that it resumes first. Every switch-in starts a fresh slice.

**Blocking and timeouts.** A task that blocks leaves the ready queue and is inserted into the object's wait list in priority order, and, if it has a timeout, into one timeout list sorted by the distance of its wake tick from now. Distances are computed modulo 2^32, so ordering and expiry are correct across the tick counter wrapping. Waking a task (by a give, a send, a set, or an unlock that hands the mutex over) removes it from both lists.

**Priority inheritance.** A task's effective priority is never patched incrementally: it is recomputed as the best of its base priority, the ceilings of the ceiling-protocol mutexes it holds, and the best waiter of each inheritance mutex it holds. When a task blocks on a mutex the kernel recomputes the owner's priority and, if the owner is itself blocked on a mutex, follows the chain of owners (transitive inheritance). Because waiter lists are kept in priority order, a priority change also re-sorts the task inside the list it waits on. An unlock recomputes the releasing task's priority from the mutexes it still holds, and a waiter that times out triggers a recomputation of the owner it was donating to. The immediate ceiling protocol raises a task to the mutex's ceiling as soon as it locks it; on one processor that makes the classic opposite-order deadlock impossible, which a test shows next to the inheritance version that has to refuse the second lock.

**Host port.** Each task has its own stack. The x86-64 routine pushes the six callee-saved registers, stores the stack pointer, loads the other task's, pops and returns; the arm64 routine does the same with x19 to x30 and d8 to d15. A new task's stack is laid out so that the first switch "returns" into a trampoline that calls the task function. `ucontext` is the fallback: it is marked deprecated on macOS and makes a system call per switch to save the signal mask, which is why it is not the default. Under AddressSanitizer every switch is announced with `__sanitizer_start_switch_fiber`.

**Simulated time and interrupts.** `cr_work(n)` consumes *n* subticks of CPU time. The start of every subtick, and the end of every critical section, is an interrupt point: due tick interrupts are delivered, then simulated external interrupts, then any pending context switch. A tick that falls due exactly when a task's work ends is delivered right away, but its preemption waits for the next interrupt point, so a job that ends on a tick boundary completes before a task released at that tick starts. Critical sections hold interrupts back until they end. In tickless mode the idle task jumps time straight to the next wake-up or interrupt and announces all elapsed ticks with one interrupt; the kernel advances its counter over ticks in which nothing can wake in one step.

**Response-time analysis.** For each periodic task the worst-case response time is the smallest fixed point of R = C + B + sum over higher-priority tasks j of ceil(R / T_j) C_j, iterated from R = C + B and abandoned once it passes the deadline. The blocking term B comes from the scenario: under the ceiling protocol it is the longest critical section of a lower-priority task on a mutex whose ceiling is at least the task's priority; under inheritance it is the smaller of the sum over such mutexes and the sum over such lower-priority tasks, where a mutex locked while another is held inherits that one's ceiling for the analysis (a waiter can push through a chain of nested sections); without a protocol it is unbounded whenever a task of intermediate priority, or another task at the holder's priority, exists. For a synchronous release with exact execution times the first job of each task completes exactly at R, and the tests check that equality and that the RTA verdict agrees with a simulation over the hyperperiod for every random set. With blocking, 400 random scenarios with shared and nested mutexes and random release offsets are simulated, and no job exceeds a bound the analysis gives. For scenario files the analysis is marked as not applicable to a task when it, or a task at higher or equal priority, suspends itself (waits on a semaphore, queue, event or delay) or is not periodic.

## Build, test, run

```sh
cmake -S . -B build && cmake --build build -j 4     # or: sh scripts/build.sh
build/cobblerest-tests .                            # unit, scenario, stress and RTA tests
sh scripts/planted_bugs.sh                          # 10 planted bugs, each must be caught
sh scripts/build_cortex_m.sh                        # needs arm-none-eabi-gcc
build/cobblerest-sim examples/pathfinder.cfg --seed 1 --trace out.json
build/cobblerest-sim examples/pathfinder.cfg --protocol inherit
build/cobblerest-rta examples/rm-ceiling.cfg
build/cobblerest-bench
sh scripts/record_web.sh build/cobblerest-sim       # regenerate web/data/traces.js
```

A scenario file declares objects, tasks and interrupts; a task's operations run once per job:

```
ticks 300
subticks 10
mutex bus inherit                  # none | inherit | ceiling [C]
sem ready 0 8                      # initial, maximum
queue samples 4
event flags
task bc_dist prio 1 period 50 offset 3 : work 1, lock bus, work 2, unlock bus, work 1
task logger  prio 4 jobs 40 : take ready, work 1-3      # work range drawn from the seed
irq at 7 every 10 : send samples
random_irq 300 : give ready
```

`cobblerest-sim examples/pathfinder.cfg` prints for each task the jobs released and completed, deadline misses, the first and worst response time, and the RTA prediction:

```
task         prio   jobs   done  miss      first      worst      rta R    tmo
bc_dist         1      6      6     2       66.0       66.0  unbounded      0
comms           2      2      2     0       60.0       60.0         72      0
asi_met         3      3      3     0       74.0       74.0         74      0
```

With `--protocol inherit` the worst response of bc_dist drops from 66 ticks to 6 (the analysis bound is 8).

## Tests

`cobblerest-tests` runs 46 test functions with about 84,000 checks, all against values worked out by hand or from first principles: exact switch sequences for preemption, round robin and slice reset; delay-until across the tick counter wrapping; identical schedules with and without tickless idle and fewer tick interrupts; an interrupt waking a task mid-tick; a give racing a timeout on the same tick, in both orders, without losing a unit; wake-up order of semaphores and of blocked senders and receivers; event groups with clear-on-exit; timers across wraparound; direct, transitive and partial-release inheritance; a timed-out waiter dropping its donation; the deadlock under inheritance and its absence under the ceiling protocol; the Pathfinder scenario; textbook RTA values (Burns and Wellings; Lehoczky, Sha and Ding; sets above the Liu and Layland bound), each also simulated; and 160 random task sets compared with simulation.

The stress test runs 14 tasks at 4 priority levels with time slicing for 12,000 ticks across the tick counter wrapping, for four seeds (two of them tickless). The tasks take nested mutexes of both protocols, semaphores, a 3-slot queue, an event group and delays with random timeouts, while a random interrupt gives, sends, sets and clears. The full invariant check runs after each of the roughly 58,000 operations per seed, message order per sender is checked, semaphore and queue units are accounted for, and the same seed must reproduce the same 87,000-event trace hash.

The `verify/` group checks the kernel against things that share no code with it. A 30-line reference scheduler (an array of remaining execution times, advanced one tick at a time) predicts the completion tick of every job of 300 random task sets with random offsets and priorities, about half of them overloaded, and the kernel must match all 24,543 completions, with and without tickless idle. A run stopped and continued twice must produce the same trace as one uninterrupted run. The Pathfinder trace is read event by event: without a protocol no priority changes and comms runs for 60 ticks while bc_dist waits for the bus; with inheritance asi_met is raised to priority 1 at the tick bc_dist blocks. In 400 random scenarios with nested mutexes (inheritance, ceilings, or a mix that includes unprotected ones), none of the 1,452 tasks with a bound exceeds it and 159 reach it exactly. A second randomized run drives software timers, an unprotected mutex, absolute delays and yields under time slicing across the tick wrap, with the invariant check after every operation, and requires the periodic timer to fire on every seventh tick.

`scripts/planted_bugs.sh` plants ten bugs one at a time, rebuilds and runs the suite: inheritance not propagated transitively, priority dropped to base on releasing one of two mutexes, waiters queued FIFO, a tick distance off by one when a deadline wraps past zero, the slice not reset after preemption, a timed-out waiter that keeps donating, event bits cleared before later waiters are checked, a queue receive that forgets a blocked sender, a ceiling checked only while the mutex is free, and a timeout of more than half the tick range that is not clamped. All ten are caught, each deterministically.

## Benchmarks

Host port on the x86-64 macOS machine it was developed on, while that machine was busy with other work (assembly switch, `-O2`, wall clock, 1,000,000 iterations each):

| operation | ns |
|---|---:|
| context switch (yield between two tasks, per switch) | 28.2 |
| semaphore give + take, uncontended | 33.4 |
| mutex lock + unlock (inheritance), uncontended | 61.5 |
| queue send + receive, 4-byte item | 53.3 |
| event set + clear | 33.6 |
| semaphore ping-pong round trip (2 blocking hand-offs, 2 switches) | 143.2 |

Schedulability of random task sets (400 per row; periods from {10, 20, 25, 40, 50, 100, 200}, utilisations uniform on the simplex, execution times rounded to whole ticks, which raises the mean utilisation above the target; implicit deadlines; rate-monotonic priorities). "Simulation: no miss" runs every set over its hyperperiod from a synchronous release:

| n | mean U | Liu & Layland test | RTA schedulable | simulation: no miss |
|---:|---:|---:|---:|---:|
| 5 | 0.676 | 0.920 | 1.000 | 1.000 |
| 5 | 0.773 | 0.242 | 1.000 | 1.000 |
| 5 | 0.868 | 0.000 | 0.978 | 0.978 |
| 5 | 0.922 | 0.000 | 0.900 | 0.900 |
| 5 | 0.972 | 0.000 | 0.677 | 0.677 |
| 10 | 0.759 | 0.290 | 0.995 | 0.995 |
| 10 | 0.848 | 0.013 | 0.965 | 0.965 |
| 10 | 0.942 | 0.000 | 0.767 | 0.767 |
| 10 | 0.987 | 0.000 | 0.557 | 0.557 |

The Liu and Layland bound (0.743 for 5 tasks, 0.718 for 10) is sufficient but far from necessary: most sets up to a utilisation of about 0.85 are schedulable. The exact test and the simulation agree on every one of the 8,800 sets in the full table (`cobblerest-bench` prints it).

## Limitations

- The host port is a simulation. Kernel operations and interrupt handlers take zero simulated time, interrupts do not nest, and interrupt points exist only inside `cr_work` and at the end of critical sections. Context-switch overhead is not modelled, so the analysis and the simulation agree exactly only because both ignore it.
- The Cortex-M port has only been compiled, and linked against a stub C library, never run. It does not save floating-point registers and does not implement tickless idle.
- The response-time analysis assumes independent periodic tasks with deadlines no longer than their periods and no self-suspension; `cobblerest-rta` flags tasks that block on anything other than mutexes, and treats equal-priority tasks as interfering in full. The inheritance blocking term is the classical bound, not a tight one.
- A task must release its mutexes before it exits. Priorities of user tasks are 1 to 30 in scenario files (0 is the timer service task). Finite timeouts and delays are clamped to 2^31 - 1 ticks.
- The arm64 switch routine has been assembled, linked and read, but never executed: the machine this was built on is x86-64, and the CI workflow (Linux with gcc and clang, macOS on arm64, sanitizers, the Cortex-M link) has not run yet.
- Benchmarks are from one machine and measure the host port, not an embedded target.

## License

MIT, see [LICENSE](LICENSE).
