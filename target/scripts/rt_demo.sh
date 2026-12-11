#!/bin/sh
# Real-time demonstration (used in the video and the codelab).
# Requires `./vspps.sh start` first. Three phases, ~45 s total:
#   1. baseline: feeder at SCHED_FIFO 40, idle system
#   2. CPU hogs: one spinning thread per CPU at priority 9 -> every CPU is 100% busy,
#      yet the feeder (40) keeps its timing and no alert is raised
#   3. priority mistake: feeder restarted at priority 5, below the hogs
#      -> the feeder starves, and vss_guard (supervisor at 45) raises STALE alerts
# The hogs run at 9, just below the default priority 10 of the shell, sshd and vss_gateway,
# so the console and the cockpit stay responsive during the whole demo.
D=$(cd "$(dirname "$0")" && pwd)
ROOT=${VSPPS_ROOT:-/pps/vss}
LOG=${VSPPS_LOG:-$D/log}
HOG_THREADS=${HOG_THREADS:-0}   # 0 = one per online CPU
HOG_PRIO=${HOG_PRIO:-9}
mkdir -p "$LOG"

alert_count() {
    c=$(grep '^count:n:' "$ROOT/VSPPS.Alerts" 2>/dev/null)
    c=${c#count:n:}
    echo "${c:-0}"
}

feeder_ticks() {
    t=$(grep '^ticks:n:' "$ROOT/VSPPS.Feeder" 2>/dev/null)
    echo "${t#ticks:n:}"
}

# The feeder writes VSPPS.Feeder itself, once a second. A starved feeder cannot, so its
# last statistics would be stale: check that the tick counter still moves before showing them.
show() {
    t1=$(feeder_ticks)
    sleep 2
    t2=$(feeder_ticks)
    now=$(alert_count)
    echo "== $1"
    if [ "$t1" = "$t2" ]; then
        echo "feeder: no statistics update for 2 s (starved); its last published numbers are stale"
    else
        echo "feeder: $((t2 - t1)) ticks in 2 s; $(grep -E "jitter_p99_us|window_max_us|overruns|priority" "$ROOT/VSPPS.Feeder" | tr '\n' ' ')"
    fi
    grep -E "p50_us|p99_us" "$ROOT/VSPPS.Latency" | tr '\n' ' '; echo
    n=$((now - PHASE_START))
    if [ "$n" -gt 0 ]; then
        echo "alerts raised in this phase: $n   last: $(grep -E '^last(_kind)?:' "$ROOT/VSPPS.Alerts" | tr '\n' ' ')"
    else
        echo "alerts raised in this phase: 0"
    fi
}

restart_feeder() {
    slay -f vss_feeder 2>/dev/null
    sleep 1
    "$D/vss_feeder" -r "$ROOT" -p "$1" -v > "$LOG/vss_feeder.log" 2>&1 &
    sleep 2
}

# start from a known state; the STALE alerts caused by the restart gap itself are raised
# before PHASE_START is taken, so they are not counted in any phase
restart_feeder 40
sleep 3
PHASE_START=$(alert_count)
sleep 3
show "phase 1: idle system, feeder SCHED_FIFO 40"

PHASE_START=$(alert_count)
"$D/cpu_hog" -n "$HOG_THREADS" -p "$HOG_PRIO" -s 12 &
sleep 8
show "phase 2: CPU hogs on every CPU at prio $HOG_PRIO, feeder at 40 (expect: same jitter, 0 alerts)"
sleep 3

restart_feeder 5
PHASE_START=$(alert_count)
"$D/cpu_hog" -n "$HOG_THREADS" -p "$HOG_PRIO" -s 10 &
sleep 6
show "phase 3: feeder demoted to prio 5, below the hogs (expect: feeder starves, STALE alerts from vss_guard)"
sleep 3

restart_feeder 40
echo "== restored feeder at priority 40"
