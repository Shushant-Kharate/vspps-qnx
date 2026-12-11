#!/bin/sh
# VSPPS control script for the QNX 8.0 target.
#   ./vspps.sh start     start the broker (if needed), vss_feeder, vss_guard, vss_gateway
#   ./vspps.sh stop      stop the VSPPS processes (the broker keeps running, with its objects)
#   ./vspps.sh stop-all  also stop vsbrokerd (all objects are lost; it keeps them in RAM only)
#   ./vspps.sh status    processes + live statistics objects
#   ./vspps.sh watch     print every PPS change under /pps/vss (Ctrl+C to stop)
# Logs go to ./log next to this script (/data is always writable on mkqnximage images;
# /tmp may not exist). Override with VSPPS_LOG=/some/dir.
D=$(cd "$(dirname "$0")" && pwd)
ROOT=${VSPPS_ROOT:-/pps/vss}
LOG=${VSPPS_LOG:-$D/log}
PERSIST=${VSPPS_PERSIST:-/data/var/pps}
FEEDER_PRIO=${FEEDER_PRIO:-40}
GUARD_PRIO=${GUARD_PRIO:-45}
PORT=${PORT:-8080}

# Which broker serves /pps:
#   VSPPS_BROKER=auto (default)  use /pps if it is already mounted, else the QNX 'pps' server if it
#                                is installed, else vsbrokerd (ours; SDP 8.0 ships no pps)
#   VSPPS_BROKER=vsbrokerd|pps   force one
#   VSPPS_STRICT=1               start vsbrokerd in strict mode: writes to /pps/vss that break the
#                                VSS spec (unknown attribute, wrong type, out of range) are refused
BROKER=${VSPPS_BROKER:-auto}
STRICT_OPT=""
[ "${VSPPS_STRICT:-0}" = 1 ] && STRICT_OPT="-s vss"
start_pps() {
    if [ -d /pps ]; then
        echo "using the PPS service already mounted at /pps"
        return 0
    fi
    if [ "$BROKER" != vsbrokerd ] && command -v pps >/dev/null 2>&1; then
        mkdir -p "$PERSIST" 2>/dev/null
        echo "starting the QNX pps server with persistence in $PERSIST"
        pps -p "$PERSIST" &
    elif [ "$BROKER" = pps ]; then
        echo "VSPPS_BROKER=pps but no 'pps' binary is on PATH (QNX SDP 8.0 does not include it)."
        exit 1
    elif [ -x "$D/vsbrokerd" ]; then
        mkdir -p "$LOG"
        echo "starting vsbrokerd (PPS-compatible broker) at /pps${STRICT_OPT:+, strict mode}"
        "$D/vsbrokerd" -m /pps $STRICT_OPT > "$LOG/vsbrokerd.log" 2>&1 &
    else
        echo "No PPS service: /pps does not exist, no 'pps' on PATH and no $D/vsbrokerd."
        exit 1
    fi
    i=0
    while [ ! -d /pps ] && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done
    [ -d /pps ] || { echo "the PPS service did not come up"; exit 1; }
}
case "$1" in
start)
    start_pps
    mkdir -p "$ROOT" "$LOG"
    "$D/vss_feeder" -r "$ROOT" -p "$FEEDER_PRIO" -v > "$LOG/vss_feeder.log" 2>&1 &
    sleep 1
    "$D/vss_guard" -r "$ROOT" -p "$GUARD_PRIO" > "$LOG/vss_guard.log" 2>&1 &
    "$D/vss_gateway" -r "$ROOT" -l "$PORT" -w "$D/web" > "$LOG/vss_gateway.log" 2>&1 &
    sleep 1
    echo "VSPPS running. Cockpit: http://<target-ip>:$PORT/   logs: $LOG/vss_*.log"
    echo "Objects:"; ls "$ROOT"
    ;;
stop)
    slay -f vss_gateway vss_guard vss_feeder cpu_hog 2>/dev/null
    echo "stopped"
    ;;
stop-all)
    slay -f vss_gateway vss_guard vss_feeder cpu_hog vsbrokerd 2>/dev/null
    echo "stopped, including vsbrokerd"
    ;;
status)
    pidin | grep -E "vss_|cpu_hog|pps|vsbrokerd" | grep -v grep
    echo "--- $ROOT/VSPPS.Feeder";  cat "$ROOT/VSPPS.Feeder"
    echo "--- $ROOT/VSPPS.Latency"; cat "$ROOT/VSPPS.Latency"
    echo "--- $ROOT/VSPPS.Alerts";  cat "$ROOT/VSPPS.Alerts"
    ;;
watch)
    cat "$ROOT/.all?wait,delta"
    ;;
*)
    echo "usage: $0 start|stop|stop-all|status|watch"
    exit 1
    ;;
esac
