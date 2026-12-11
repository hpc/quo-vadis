# Coupled Prime Example

`example-prime-coupled` is a small coupled MPI + OpenMP program whose two phases
want different run-time geometries (ranks x threads, binding, leader placement).
It compares four ways to run such a code, one of which uses Quo Vadis (QV) to
change the geometry between the phases at run time.

## Overview

| Phase | Work | Best geometry |
| ----- | ---- | ------------- |
| 1 (screen) | Miller-Rabin test of every odd number in [3, N]. Each test is independent. | One single-threaded rank per core, each bound to its own core. |
| 2 (evaluate) | A series sum for each prime found in Phase 1. The cost of one prime grows with `sqrt(p)`. | A few leaders that hold all primes of a resource and spread them over its cores with OpenMP. |

Between the phases, the primes move from all ranks to the leader of each group,
and the leader widens its binding to all cores of the group. This step is the
*remap*.

### Modes

The configuration is selected with `--mode`:

| Mode | Description |
| ---- | ----------- |
| `mpi-only` | Flat MPI with one rank per core and no remap. |
| `hybrid` | Fixed MPI + OpenMP with H ranks of T threads and no remap. The threads idle in Phase 1. |
| `agglom` | Hand-coded agglomeration (like PETSc PCTELESCOPE or the rank reduction on hypre coarse levels), with one unbound rank per core and a leader count from the command line. |
| `qv` | The same agglomeration with QV, which finds the topology at run time and changes the binding. The program makes the split scope in every repetition. |
| `qv-cached` | Like `qv`, but the split scope and its communicator are made once, which shows the steady-state cost. |
| `qv-cached-all` | Like `qv-cached`, and the thread scopes of the leader are made once too. Only the gather, the rebinds, and the barrier remain in every repetition. |

### Layouts

The candidates are assigned to ranks with `--layout`:

- `strided`: blocks of 4096 odd candidates go to the ranks in turn, so every
  rank gets a balanced share of primes.
- `blocked`: each rank gets one contiguous range. The ranks with high numbers
  get fewer primes that cost more, so the modes that do not gather (`mpi-only`
  and `hybrid`) are unbalanced in Phase 2.

### Number of leaders

The number of leaders differs between `agglom` and `qv`:

- `qv` asks Quo Vadis at run time and makes one group for each `--granularity`
  resource (`numa` by default, or `socket` or `machine`). The banner prints the
  count as `qv workers`.
- `agglom` takes the count from `--leaders-per-node`. A group is a run of
  consecutive ranks of the node, and nothing is pinned, so the groups match the
  NUMA domains only if the launcher places the ranks in order and the count
  equals the number of domains. Because a group has ceil(ranks / leaders)
  ranks, `agglom` makes fewer groups than leaders when the rank count of the
  node is not a multiple of the leader count. `run-sweep.sh` sets the count to
  the number of NUMA nodes of a node.

On several nodes, each node makes its own groups: the `qv` modes have one group
for each `--granularity` resource of each node, with one leader per group. The
start-up binding of the `qv` modes (`bind_own_core()`) also works for each node
on its own, so a node with more ranks than cores binds nothing. Note that the
`qv workers` line of the banner is the count of one node, not of the whole job.

The top of `example-prime-coupled.cc` has the full description and the
analogies to real HPC codes.

## Building

The example builds with the rest of the project when both MPI and OpenMP are
found:

```shell
cmake -DCMAKE_BUILD_TYPE=Release ..
cmake --build . --target example-prime-coupled
```

Use a `Release` build for any timing.

## Running

### Prerequisites

The `qv` modes need a running `quo-vadisd`. Start a daemon and point the
program at it:

```shell
# Start the daemon in the foreground on a chosen port.
quo-vadisd --no-daemonize --port 55999 &

# Tell the program which port to use.
export QV_PORT=55999
```

### Examples

The following examples use MPICH on a node with 6 cores and one NUMA node:

```shell
# Flat MPI, one rank bound to each core.
mpiexec -bind-to core -n 6 example-prime-coupled --mode mpi-only

# Hand-coded agglomeration onto one leader per node.
mpiexec -bind-to none -n 6 example-prime-coupled --mode agglom \
    --leaders-per-node 1

# Quo Vadis, printing each leader's binding before and after the rebind.
mpiexec -bind-to none -n 6 example-prime-coupled --mode qv --show-binding
```

### Process binding matters

Do not launch the `qv` mode with `-bind-to core` for real runs. A rank that
starts bound to one core and widens its binding later runs OpenMP loops with
many barriers more slowly. On a 6-core aarch64 VM with GCC 14 libgomp, the loop
took 0.135 s with 3000 barriers in each step, against 0.046 s for an unbound
launch.

The cause is in libgomp, the GNU OpenMP runtime. It counts the CPUs of the
process mask once, when it loads, and if it later runs more threads than that
count, it treats the node as oversubscribed. A waiting thread then spins for
100 iterations and sleeps in a futex, so every barrier costs a wake-up. No
environment variable changes the count. With `OMP_WAIT_POLICY=active` the limit
is 1000 spins, which is still short, and `GOMP_SPINCOUNT` can lower the limit
but not raise it.

The `qv` mode therefore starts unbound and binds each rank to its own core
right after `MPI_Init`. If the launcher must bind the ranks, give each rank a
mask that is as wide as the widest binding it will use, for example with
`taskset -c 0-$(($(nproc --all) - 1))` in front of the program.

> **Verify the binding.** Check the binding of every configuration before you
> trust its timing. For the `qv` mode, `--show-binding` prints the binding of
> each leader before and after the rebind.

### Analysis options

Run the program with `--help` for the full list of options. The following
options help with analysis:

| Option | Description |
| ------ | ----------- |
| `--per-rep` | Print the timings of every repetition. |
| `--probe` | Measure the barriers that idle ranks use. |
| `--loops K` | Run Phase 2 as K consecutive OpenMP loops with a barrier each. A large K makes the barrier cost of the OpenMP runtime visible (see `bind_own_core()` in the program). |
| `--p2 memory --table-mb M` | Replace the compute-bound Phase 2 kernel with a memory-bound one (see [Memory-bound Phase 2](#memory-bound-phase-2)). |
| `--schedule` | Change the work from one repetition to the next (see [Changing work](#changing-work)). |
| `--adapt` | Make `agglom` and `qv` gather only when the survivors are unbalanced. |
| `--idle-wait spin` | Make the idle ranks wait in `MPI_Barrier`, which spins. Compare `eval` with the default to see what idle ranks cost the leader. |

### Changing work

By default every repetition does the same work, so the best geometry never
changes. `--schedule` gives each repetition its own work:

```shell
mpiexec -bind-to none -n 6 example-prime-coupled --mode qv --adapt --reps 4 \
    --schedule 2000000:3:1:s,2000000:1:16:b --per-rep
```

A step is `n:work1:work2:layout`, where `s` is strided and `b` is blocked, and
an empty field uses the global option. The steps repeat in turn. With a
schedule, the result row holds the sums over the repetitions, which is the time
of the whole job.

`--adapt` is a run-time policy of `agglom` and `qv`. After Phase 1 the ranks
compare the cost of their survivors and gather only if the largest cost is more
than `--adapt-threshold` (default 1.10) times the mean. The policy is the same
code in both modes, and the `# rep` lines show `remapped=0` or `remapped=1`.

### Memory-bound Phase 2

The default Phase 2 kernel is compute bound, so placement does not change its
speed. With `--p2 memory`, each prime instead loads random words from a table
of `--table-mb` MB (rounded down to a power of two). If the table is larger
than the caches, the speed depends on the memory system.

- Every rank holds its own copy of the table and touches it before the timed
  repetitions, as a flat MPI code does with a replicated table.
- The program stops if the copies on one node exceed `--mem-budget-mb` (default
  6144).
- The kernel adds integers, so the result is exact and does not depend on the
  order of the additions. The sweep checks it like any other result.
- On a node with one NUMA domain, the option can show a shared memory bandwidth
  and the footprint of the copies, but it cannot show NUMA placement.

### Sweeping configurations

`run-sweep.sh` runs every configuration `LAUNCHES` times, interleaved, for each
layout and Phase 2 multiplier, and prints the median, minimum, and maximum of
the total time. It checks that every launch prints the same result, and a
launch that exits with a non-zero status (for example, after a failed
prime-count check) stops the sweep.

```shell
export PATH=/usr/lib64/mpich/bin:$PATH
QV_DAEMON=build/src/quo-vadisd HYBRID_RANKS="1 2 3" \
examples/prime-coupled/run-sweep.sh \
    build/examples/prime-coupled/example-prime-coupled 6 1 2000000 3 3 sweep.dat
```

The arguments are the binary, the cores per node, the NUMA nodes per node, N,
`--work1`, and `--reps`; the top of the script lists the environment
variables. The binding options in the script are the MPICH (Hydra) form.
`RANKS` sets the rank count of the configurations without a fixed hybrid
geometry, so you can test fewer or more ranks than cores. The configurations
run in a different order in every round of launches.

For a dynamic cell, set `SCHEDULE`. The sweep then computes two lower bounds
from the per-step times of the fixed configurations: `oracle` (the best fixed
geometry for each phase of each step, with a free remap) and `oracle_step` (the
best fixed geometry for each whole step).

## Output

The program prints one result row, followed by lines that start with `#`:

```
mode  phase1(s)  remap(s)  phase2(s)  total(s)  result
```

Each time is the maximum over the ranks for one repetition, and the program
then takes the minimum over the repetitions.

Three more `#` lines show what the program computed and test the answer. For
example:

```
# work (per repetition): candidates=499999 mr_tests=499999 primes=78498 p2_terms=203263740
# rate: phase1 = 8.54 Mtests/s (1.423 per core), phase2 = 6564.64 Mterms/s (1094.106 per core)
# check: n=1000000 primes=78498 expected=78498 (table) PASS
```

- `work` gives the totals over all ranks. `candidates` is the number of odd
  numbers that Phase 1 tests, and `mr_tests` is `candidates` times `--work1`.
  `primes` is the number of primes that Phase 1 finds, and `p2_terms` is the
  number of series terms that Phase 2 runs (`p2_loads` with `--p2 memory`). The
  work does not depend on the mode, so all modes print the same numbers. With
  `--schedule`, the line says `total` and holds the sum over all repetitions.
- `rate` is the work divided by the phase time of the result row, in millions
  per second. "Per core" divides by all cores of all nodes, which assumes that
  all of these cores work in the phase. If the leaders do not use all cores in
  Phase 2, the per-core rate of Phase 2 is a lower bound.
- `check` compares `primes` with the known number of primes up to `n`. The
  program has a table for `n` = 10, 100, ..., 10^9; for other `n` up to 2^28 it
  runs a serial sieve on rank 0 after the timed repetitions. The check prints
  `PASS` or `FAIL`, or `skipped` for a larger `n`. After a `FAIL`, all ranks
  exit with a non-zero status. With `--schedule`, there is one `check` line for
  each different `n`.

## Interpreting the results

- The three phase columns are minimums of their own. They need not come from
  the same repetition, so `phase1 + remap + phase2` can be larger than `total`,
  which is the minimum of the per-repetition sums. The `# best-rep` line has
  all times of that one repetition, so its numbers add up, and `--per-rep`
  prints one such line for every repetition.
- `remap` does not measure the same thing in every mode. In `mpi-only` and
  `hybrid` it is two back-to-back barriers (about zero). In `agglom` and `qv`
  it is the split, the gather, and the setup of the leaders; the `qv` remap
  does not include the rebind.
- In `agglom` and `qv`, the other ranks wait inside the Phase 2 interval, in
  `wait_ibarrier()` or in `qv_barrier()`.
- Every mode ends the timed interval with a barrier after the final
  `MPI_Allreduce`.
- The `# best-rep` and `# rep` lines split the time into `split`, `dup`,
  `gather`, `rebind`, `thsplit` (thread split), `thbind` (bind of thread 0),
  `eval` (the parallel loop of the leader), and `wait` (a rank that is not a
  leader). Each is the largest over the ranks. The parts of the remap need not
  add up to `remap`, because `remap` also holds the wait for the slowest rank.
  The `qv` modes pay for `thsplit` and for the first `qv_barrier` on a group
  inside Phase 2.
- The sweep reports the median over launches of the per-launch total.
- The ratios are time divided by time, so `qv / best_fixed` below 1 means that
  `qv` is faster. `best_fixed` is the best of `mpi-only` and the `hybrid`
  configurations, and `qv / agglom` is the comparison with the plain-MPI
  control.
- A difference smaller than the run-to-run noise of the machine is not a win,
  so measure the noise first.
