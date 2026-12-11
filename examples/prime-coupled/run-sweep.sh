#!/bin/bash
#
# Copyright (c)      2026 Triad National Security, LLC
#                         All rights reserved.
#
# This file is part of the quo-vadis project. See the LICENSE file at the
# top-level directory of this distribution.
#
# Sweep driver for example-prime-coupled.
#
# For each candidate layout and Phase 2 work multiplier it launches every
# configuration LAUNCHES times and reports the median, minimum, and maximum
# total time. The launches of the configurations interleave, so a slow drift of
# the machine does not favor one configuration. The script enforces the
# correctness gate: every launch of every configuration must print the same
# result (relative difference at most TOL). It exits with status 1 if one does
# not. It also exits with status 1 if a launch fails, for example after the
# program finds a wrong number of primes.
#
# The configurations do not share a launch. Without Quo Vadis you cannot change
# the launch geometry inside one job, so each configuration has its own
# geometry and binding, written here in the MPICH (Hydra) form.
#
#   mpi-only        one rank per core, -bind-to core.
#   hybrid-HxT      H ranks of T threads each. One rank is unbound. Other H use
#                   a user binding list. OMP_PROC_BIND=spread OMP_PLACES=cores.
#                   Phase 1 runs on H ranks only (under-subscribed).
#   hybrid-over     one rank per core, every rank also threads (over-
#                   subscribed). It should match mpi-only for compute-bound
#                   work, because the threads share one core.
#   agglom          plain MPI+OpenMP control for qv. One rank per core,
#                   UNBOUND launch. The program gathers the primes onto a
#                   leader by hand. Nothing is pinned.
#   agglom-L<k>     agglom with k leaders per node, chosen by hand.
#   agglom-adapt    agglom that gathers only when the survivors are unbalanced
#                   (the program option --adapt). The plain-MPI control for
#                   qv-adapt.
#   qv-adapt        qv with the same policy.
#   agglom-spin, qv-spin
#                   agglom and qv with idle ranks that spin in MPI_Barrier
#                   (--idle-wait spin). A control that shows what idle ranks
#                   cost the leader's threads.
#   qv-cached-adapt qv-cached with the same policy.
#   qv              Quo Vadis. One rank per core, UNBOUND launch. Each rank
#                   takes its own core from Quo Vadis right after MPI_Init.
#   qv-cached       qv with the split scope made once. It separates the one-time
#                   setup from the steady-state cost.
#   qv-cached-all   qv-cached, with the thread scopes of the leader made once
#                   too. The cost of the mechanism in a code that caches its
#                   scopes.
#   qv-core         qv launched with -bind-to core. This is the control that
#                   shows the penalty of a core-bound launch. Do not use it for
#                   real runs.
#
# Dynamic cells: with SCHEDULE set, the program changes n, work1, work2, and the
# layout from one repetition to the next (see --schedule in the program). The
# sweep then runs one cell. The total of a launch is the time of the whole job,
# summed over the repetitions. The sweep computes two lower bounds from the
# per-step times of the fixed configurations (mpi-only and hybrid):
#   oracle       the best fixed geometry for each phase of each step, with a
#                free remap in between;
#   oracle_step  the best fixed geometry for each whole step.
# Each uses the median over the launches. The remap of a real run is not free,
# so no run beats the oracle.
#
# best_fixed is the smallest median among mpi-only and hybrid configurations
# (one geometry for the whole job). The qv column is compared with it and with
# agglom. Each ratio is the time of qv divided by the other time. A ratio below
# 1 means qv is faster (0.80 is 20% less time). A ratio above 1 means it is
# slower.
#
# The configurations run in a different order in every round of launches (the
# order rotates). So no configuration always follows the same neighbor.
#
# Why qv launches unbound and qv-core exists: a rank that the launcher binds
# to one core, and that widens its binding later, runs OpenMP loops with many
# barriers more slowly (3 times slower at 3000 barriers per step on a 6-core
# aarch64 VM). libgomp counts the CPUs of the mask once, when it loads. If it
# later runs more threads than that, it treats the node as oversubscribed and
# its waiting threads sleep in a futex after 100 spins (1000 spins with
# OMP_WAIT_POLICY=active). No environment variable changes the CPU count, and
# GOMP_SPINCOUNT cannot raise the spin limit. The qv mode avoids it: it starts
# unbound and binds each rank to its own core right after MPI_Init. See
# bind_own_core() in the program. The qv-core configuration launches with
# -bind-to core to show the penalty.
#
# Requirements and limits:
#   - The binding options (-bind-to none|core|numa|socket|user:LIST) are the
#     MPICH Hydra form. Open MPI and Slurm srun use other options.
#   - The configurations assume one node. CORES is the number of cores that
#     the job may use. RANKS is the number of ranks of the configurations
#     without a fixed hybrid geometry (default CORES). Set RANKS to another
#     value to test fewer or more ranks than cores. The hybrid configurations
#     always use CORES / H threads.
#   - Each launch runs with a limit on the virtual memory of each process
#     (VMEM_KB) and a time limit (LAUNCH_TIMEOUT). The limit is per process.
#     It does not limit the sum over the ranks. The memory-bound kernel has its
#     own limit for the sum (--mem-budget-mb in PROG_EXTRA).
#   - The script starts its own quo-vadisd on QV_PORT. The port must be free.
#
# Output: a table per cell on stdout, and OUT with one row per cell. The
# columns of a row are: layout, work2, then median, minimum, and maximum of
# the total time of each configuration (in the order of CONFIGS), best_fixed,
# its label, qv / best_fixed, and qv / agglom.
#
# Usage:
#   QV_DAEMON=/path/to/quo-vadisd \
#   ./run-sweep.sh <example-binary> <cores> <resources> [N] [work1] [reps] \
#                  [out.dat]
#
#   cores     : cores per node (ranks for the full-subscription configs)
#   resources : socket/NUMA count per node
#
# Environment:
#   MPIEXEC      mpiexec command            (default: mpiexec)
#   GRANULARITY  qv resource                (default: numa; or socket)
#   LAYOUTS      candidate layouts          (default: "strided blocked")
#   WORKS        Phase 2 multipliers        (default: "1 4 16")
#   LAUNCHES     launches per cell          (default: 5)
#   RANKS        ranks of mpi-only, hybrid-over, agglom*, and qv* (default
#                CORES)
#   HYBRID_RANKS hybrid rank counts         (default: the resource count)
#   CONFIGS      configuration list         (default: see below)
#   TOL          relative result tolerance  (default: 1e-9)
#   QV_PORT      daemon port                (default: 55999)
#   LAUNCH_TIMEOUT  seconds before a launch is killed (default 300)
#   SCHEDULE     steps for a dynamic cell, for example
#                "2000000:3:1:s,2000000:1:16:b". LAYOUTS and WORKS are ignored.
#                REPS should be a multiple of the number of steps.
#   VMEM_KB      limit on the virtual memory of one process, in KB
#                (default 3000000)
#   PROG_EXTRA   extra program options, for example "--per-rep --probe"
#   RAW_DIR      if set, the full output of every launch goes to a file in this
#                directory, one file per cell and configuration, with the
#                launch command before each output
#
# Example (6 cores, one NUMA node, MPICH):
#   export PATH=/usr/lib64/mpich/bin:$PATH
#   QV_DAEMON=build/src/quo-vadisd HYBRID_RANKS="1 2 3" \
#   examples/prime-coupled/run-sweep.sh \
#       build/examples/prime-coupled/example-prime-coupled 6 1 \
#       2000000 3 3 sweep.dat

set -euo pipefail

BIN="${1:?path to example-prime-coupled binary required}"
CORES="${2:?cores per node required}"
RESOURCES="${3:?resource (socket/NUMA) count per node required}"
N="${4:-5000000}"
WORK1="${5:-3}"
REPS="${6:-3}"
OUT="${7:-sweep.dat}"

LAYOUTS="${LAYOUTS:-strided blocked}"
WORKS="${WORKS:-1 4 16}"
LAUNCHES="${LAUNCHES:-5}"
MPIEXEC="${MPIEXEC:-mpiexec}"
GRANULARITY="${GRANULARITY:-numa}"
PORT="${QV_PORT:-55999}"
HYBRID_RANKS="${HYBRID_RANKS:-$RESOURCES}"
RANKS="${RANKS:-$CORES}"
TOL="${TOL:-1e-9}"
PROG_EXTRA="${PROG_EXTRA:-}"
# The words of PROG_EXTRA, one array element each, for the launch command.
read -r -a EXTRA_ARGS <<<"$PROG_EXTRA"
VMEM_KB="${VMEM_KB:-3000000}"
SCHEDULE="${SCHEDULE:-}"
STEPDIR=""
if [ -n "$SCHEDULE" ]; then
    LAYOUTS="sched"
    WORKS="dyn"
    STEPDIR="$(mktemp -d)"
fi
RAW_DIR="${RAW_DIR:-}"
LAUNCH_TIMEOUT="${LAUNCH_TIMEOUT:-300}"

case "$GRANULARITY" in
    numa|socket) ;;
    *) echo "$0: GRANULARITY must be numa or socket" >&2; exit 1 ;;
esac

if [ -z "${QV_DAEMON:-}" ]; then
    echo "$0: QV_DAEMON must point to the quo-vadisd binary" >&2
    exit 1
fi
if [ "$CORES" -lt 1 ] || [ "$RESOURCES" -lt 1 ] || [ "$LAUNCHES" -lt 1 ]; then
    echo "$0: cores, resources, and LAUNCHES must be positive" >&2
    exit 1
fi

if [ -z "${CONFIGS:-}" ]; then
    CONFIGS="mpi-only"
    for h in $HYBRID_RANKS; do
        CONFIGS="$CONFIGS hybrid-${h}x$(( CORES / h ))"
    done
    CONFIGS="$CONFIGS hybrid-over agglom qv qv-cached qv-core"
fi

# Start a daemon for the duration of the sweep and wait until it listens. Every
# qv launch needs it. The other launches ignore it.
"$QV_DAEMON" --no-daemonize --port "$PORT" >/dev/null 2>&1 &
qvdpid=$!
cleanup() {
    kill "$qvdpid" 2>/dev/null || true
    wait "$qvdpid" 2>/dev/null || true
    if [ -n "$STEPDIR" ]; then rm -rf "$STEPDIR"; fi
}
trap cleanup EXIT
trap 'exit 130' INT TERM
export QV_PORT="$PORT"
ready=0
for _ in $(seq 100); do
    if ! kill -0 "$qvdpid" 2>/dev/null; then
        echo "$0: the daemon exited; is port $PORT free?" >&2
        exit 1
    fi
    if (exec 3<>"/dev/tcp/127.0.0.1/$PORT") 2>/dev/null; then
        ready=1
        break
    fi
    sleep 0.1
done
if [ "$ready" -ne 1 ]; then
    echo "$0: the daemon did not listen on port $PORT" >&2
    exit 1
fi

# Builds the user binding list for H ranks of T cores: "0+1+2,3+4+5". The list
# assumes that the cores of one rank are consecutive.
user_binding() {
    local h=$1 t=$2 list="" r c
    for (( r = 0; r < h; ++r )); do
        local grp=""
        for (( c = r * t; c < (r + 1) * t; ++c )); do
            grp="${grp:+$grp+}$c"
        done
        list="${list:+$list,}$grp"
    done
    echo "$list"
}

# Fills ENVV, MPIARGS, and PROGARGS for a configuration label. PROGARGS always
# starts with "--mode M", and launch_once() selects the result row with M. The
# default MPIARGS is the unbound launch of the agglom and qv configurations. A
# hybrid launch with one rank is unbound, because one rank has no neighbor to
# overlap with. With one rank per resource it uses the resource binding. Other
# counts use an explicit list.
ENVV=(); MPIARGS=(); PROGARGS=()
config_setup() {
    ENVV=(); MPIARGS=(-bind-to none -n "$RANKS"); PROGARGS=()
    case "$1" in
        mpi-only)
            MPIARGS=(-bind-to core -n "$RANKS")
            PROGARGS=(--mode mpi-only) ;;
        hybrid-over)
            ENVV=(OMP_PROC_BIND=spread OMP_PLACES=cores)
            MPIARGS=(-bind-to core -n "$RANKS")
            PROGARGS=(--mode hybrid --threads $(( CORES / RESOURCES ))) ;;
        hybrid-*x*)
            local spec=${1#hybrid-}
            local h=${spec%x*} t=${spec#*x}
            ENVV=(OMP_PROC_BIND=spread OMP_PLACES=cores)
            if [ "$h" -eq 1 ]; then
                MPIARGS=(-bind-to none -n 1)
            elif [ "$h" -eq "$RESOURCES" ]; then
                MPIARGS=(-bind-to "$GRANULARITY" -n "$h")
            else
                MPIARGS=(-bind-to "user:$(user_binding "$h" "$t")" -n "$h")
            fi
            PROGARGS=(--mode hybrid --threads "$t") ;;
        agglom)
            PROGARGS=(--mode agglom --leaders-per-node "$RESOURCES") ;;
        agglom-spin)
            PROGARGS=(--mode agglom --leaders-per-node "$RESOURCES"
                      --idle-wait spin) ;;
        agglom-adapt)
            PROGARGS=(--mode agglom --leaders-per-node "$RESOURCES" --adapt) ;;
        agglom-L*)
            PROGARGS=(--mode agglom --leaders-per-node "${1#agglom-L}") ;;
        qv)
            PROGARGS=(--mode qv --granularity "$GRANULARITY") ;;
        qv-spin)
            PROGARGS=(--mode qv --granularity "$GRANULARITY"
                      --idle-wait spin) ;;
        qv-adapt)
            PROGARGS=(--mode qv --granularity "$GRANULARITY" --adapt) ;;
        qv-cached)
            PROGARGS=(--mode qv-cached --granularity "$GRANULARITY") ;;
        qv-cached-all)
            PROGARGS=(--mode qv-cached-all --granularity "$GRANULARITY") ;;
        qv-cached-adapt)
            PROGARGS=(--mode qv-cached --granularity "$GRANULARITY" --adapt) ;;
        qv-core)
            MPIARGS=(-bind-to core -n "$RANKS")
            PROGARGS=(--mode qv --granularity "$GRANULARITY") ;;
        *) echo "$0: unknown configuration $1" >&2; exit 1 ;;
    esac
}

# Reads values on stdin; prints "median min max". The median of an even count
# is the mean of the two middle values.
stats() {
    sort -g | awk '{ a[NR] = $1 }
        END { m = (NR % 2) ? a[(NR + 1) / 2] : (a[NR / 2] + a[NR / 2 + 1]) / 2
              printf "%.4f %.4f %.4f", m, a[1], a[NR] }'
}

# Returns success if a configuration keeps one geometry for the whole job
# (mpi-only and every hybrid).
is_fixed() {
    case "$1" in
        mpi-only|hybrid-*) return 0 ;;
        *) return 1 ;;
    esac
}

FAIL=0
REF=""
# Runs one launch of a configuration; prints the program's result row. A
# failed or timed-out launch stops the sweep, so a number never hides a fault.
launch_once() {
    local label=$1 layout=$2 w=$3 out
    local -a cellargs=(--layout "$layout" --work2 "$w")
    if [ "$layout" = sched ]; then
        cellargs=(--schedule "$SCHEDULE" --per-rep)
    fi
    config_setup "$label"
    local -a cmd=("$MPIEXEC" "${MPIARGS[@]}" "$BIN"
                  --n "$N" --work1 "$WORK1" --reps "$REPS"
                  "${cellargs[@]}" "${PROGARGS[@]}"
                  ${EXTRA_ARGS[@]+"${EXTRA_ARGS[@]}"})
    if ! out="$( (ulimit -v "$VMEM_KB"; \
                  exec timeout "$LAUNCH_TIMEOUT" \
                  env ${ENVV[@]+"${ENVV[@]}"} "${cmd[@]}") 2>&1)"; then
        echo "$0: launch failed for $label:" >&2
        echo "$out" | tail -5 >&2
        exit 1
    fi
    if [ -n "$RAW_DIR" ]; then
        mkdir -p "$RAW_DIR"
        {
            echo "### ${ENVV[*]:-} ${cmd[*]}"
            echo "$out"
        } >> "$RAW_DIR/$layout-w$w-$label.raw"
    fi
    if [ -n "$STEPDIR" ]; then
        echo "$out" | grep '^# rep ' >> "$STEPDIR/$label.steps" || true
    fi
    echo "$out" | awk -v m="${PROGARGS[1]}" \
        '$1 == m && NF >= 6 { print; exit }'
}

# Compares a result with the cell reference. The first launch of a cell is the
# reference. Sets FAIL on a mismatch.
check_result() {
    local label=$1 res=$2
    if [ -z "$REF" ]; then
        REF=$res
        return
    fi
    if ! awk -v a="$REF" -v b="$res" -v t="$TOL" \
         'BEGIN { d = a - b; if (d < 0) d = -d
                  s = (a < 0) ? -a : a
                  exit !(d <= t * s) }'; then
        echo "RESULT MISMATCH: $label has $res, reference is $REF" >&2
        FAIL=1
    fi
}

declare -A MED
{
    echo "# example-prime-coupled sweep: cores=$CORES resources=$RESOURCES" \
         "n=$N work1=$WORK1 reps=$REPS launches=$LAUNCHES"
    printf "# layout work2"
    for c in $CONFIGS; do printf " %s_med %s_min %s_max" "$c" "$c" "$c"; done
    echo " best_fixed best_fixed_label qv_over_fixed qv_over_agglom" \
         "oracle oracle_step"
} > "$OUT"

# Prints "oracle oracle_step" (seconds) for a dynamic cell. It reads the
# per-step lines of the launches of the fixed configurations (mpi-only and
# hybrid). For each configuration and step it takes the median over the
# launches. Then, for each step, it takes the smallest median over the
# configurations: for each phase (oracle), and for the whole step
# (oracle_step). The two bounds are the sums over the steps.
oracle_of() {
    local -a files=()
    local label
    for label in $CONFIGS; do
        if is_fixed "$label"; then files+=("$STEPDIR/$label.steps"); fi
    done
    awk '
    function med(key,   c, i, j, t, a) {
        c = cnt[key]
        for (i = 1; i <= c; ++i) a[i] = val[key, i]
        for (i = 2; i <= c; ++i) {
            t = a[i]
            for (j = i - 1; j >= 1 && a[j] > t; --j) a[j + 1] = a[j]
            a[j + 1] = t
        }
        return (c % 2) ? a[(c + 1) / 2] : (a[c / 2] + a[c / 2 + 1]) / 2
    }
    function lower(cur, x) { return (cur == "" || x < cur) ? x : cur }
    $1 == "#" && $2 == "rep" {
        labs[FILENAME] = 1; steps[$3] = 1
        for (i = 4; i <= NF; ++i) {
            split($i, kv, "=")
            if (kv[1] == "phase1" || kv[1] == "phase2" || kv[1] == "total") {
                key = FILENAME SUBSEP $3 SUBSEP kv[1]
                cnt[key]++
                val[key, cnt[key]] = kv[2]
            }
        }
    }
    END {
        for (st in steps) {
            b1 = ""; b2 = ""; bt = ""
            for (lab in labs) {
                b1 = lower(b1, med(lab SUBSEP st SUBSEP "phase1"))
                b2 = lower(b2, med(lab SUBSEP st SUBSEP "phase2"))
                bt = lower(bt, med(lab SUBSEP st SUBSEP "total"))
            }
            phases += b1 + b2
            whole += bt
        }
        printf "%.4f %.4f", phases, whole
    }' ${files[@]+"${files[@]}"}
}

# Prints a / b with two decimals.
ratio() {
    awk -v a="$1" -v b="$2" 'BEGIN { printf "%.2f", a / b }'
}

# Prints "a / b = ratio" for the medians of two configurations, if both ran.
ratio_line() {
    if [ -n "${MED[$1]:-}" ] && [ -n "${MED[$2]:-}" ]; then
        printf "%-15s / %-15s = %s\n" "$1" "$2" \
               "$(ratio "${MED[$1]}" "${MED[$2]}")"
    fi
}

read -ra CFGARR <<<"$CONFIGS"
ncfg=${#CFGARR[@]}

# One cell is one (layout, work2) pair. The loop over launches is outside the
# loop over configurations, so one slow minute of the machine hits all
# configurations of a cell in the same way.
for layout in $LAYOUTS; do
    for w in $WORKS; do
        REF=""
        row="$layout $w"
        echo
        echo "== layout=$layout work2=$w launches=$LAUNCHES (total seconds)"
        if [ -n "$STEPDIR" ]; then rm -f "$STEPDIR"/*.steps; fi
        printf "%-14s %10s %10s %10s\n" config median min max
        declare -A TIMES=()
        for (( round = 0; round < LAUNCHES; ++round )); do
            for (( j = 0; j < ncfg; ++j )); do
                label=${CFGARR[(j + round) % ncfg]}
                result="$(launch_once "$label" "$layout" "$w")"
                if [ -z "$result" ]; then
                    echo "$0: no result row for $label" >&2
                    exit 1
                fi
                # Columns: mode phase1 remap phase2 total result
                read -r -a cols <<<"$result"
                TIMES[$label]="${TIMES[$label]:-} ${cols[4]}"
                check_result "$label" "${cols[5]}"
            done
        done
        # best_fixed: the best of the configurations that keep one geometry for
        # the whole job (mpi-only and every hybrid).
        FIXED=""; FIXED_LABEL=""
        for label in $CONFIGS; do
            read -r -a times <<<"${TIMES[$label]}"
            read -r med mn mx <<<"$(printf '%s\n' "${times[@]}" | stats)"
            MED[$label]=$med
            printf "%-14s %10.4f %10.4f %10.4f\n" "$label" "$med" "$mn" "$mx"
            row="$row $med $mn $mx"
            if is_fixed "$label" && { [ -z "$FIXED" ] || \
               awk -v a="$med" -v b="$FIXED" 'BEGIN { exit !(a < b) }'; }
            then
                FIXED=$med; FIXED_LABEL=$label
            fi
        done
        unset TIMES
        MED[best_fixed]=$FIXED
        r1="-"; r2="-"
        if [ -n "${MED[qv]:-}" ] && [ -n "$FIXED" ]; then
            r1=$(ratio "${MED[qv]}" "$FIXED")
            echo "best_fixed     $FIXED  ($FIXED_LABEL); qv / best_fixed = $r1"
        fi
        if [ -n "${MED[qv]:-}" ] && [ -n "${MED[agglom]:-}" ]; then
            r2=$(ratio "${MED[qv]}" "${MED[agglom]}")
            echo "agglom         ${MED[agglom]}; qv / agglom = $r2"
        fi
        ORACLE="-"; ORACLE_STEP="-"
        if [ -n "$STEPDIR" ]; then
            read -r ORACLE ORACLE_STEP <<<"$(oracle_of)"
            echo "oracle         $ORACLE (best fixed geometry per phase, free" \
                 "remap); per step: $ORACLE_STEP"
            for pair in "qv-adapt agglom-adapt" "qv-cached-adapt agglom-adapt" \
                        "qv-adapt best_fixed" "agglom-adapt best_fixed"; do
                read -r num den <<<"$pair"
                ratio_line "$num" "$den"
            done
            for c in $CONFIGS; do
                echo "$c / oracle = $(ratio "${MED[$c]}" "$ORACLE")"
            done
        fi
        echo "$row ${FIXED:--} ${FIXED_LABEL:--} $r1 $r2" \
             "$ORACLE $ORACLE_STEP" >> "$OUT"
    done
done

echo
echo "Wrote $OUT"
if [ "$FAIL" -ne 0 ]; then
    echo "$0: the result check FAILED" >&2
    exit 1
fi

# vim: ts=4 sts=4 sw=4 expandtab
