#!/bin/bash
# Run one example under tools/profile-apps/profile-app.scm and send process
# CPU and memory to the bench stack once a second, next to the sampler's rows.
#
#   tools/profile-apps/run.sh BINARY APP SECONDS [LABEL] [example options...]
#   tools/profile-apps/run.sh build/curry maze4d 30
#   tools/profile-apps/run.sh build/curry spacetime 30 spacetime-spin0.9 --spin 0.9
#
# MQTT_HOST (default localhost) is the broker. The sampler only sees Scheme
# frames, so time spent inside Qt or the GPU driver is charged to <toplevel>
# whether the process was busy or waiting. cpu_pct tells those two apart.
set -u
BIN=$1; APP=$2; SECS=$3; LABEL=${4:-$APP}; shift 4 2>/dev/null || shift $#
HOST=${MQTT_HOST:-localhost}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
export CURRY_MODULE_PATH=${CURRY_MODULE_PATH:-$ROOT/lib/curry/modules}

cd "$ROOT"
"$BIN" tools/profile-apps/profile-app.scm --app "$APP" --seconds "$SECS" \
    --label "$LABEL" --mqtt "$HOST:1883" "$@" &
PID=$!

# "ps -o cputime" prints [H:]MM:SS.cc; turn it into seconds.
cpu_seconds() {
  ps -o cputime= -p "$PID" 2>/dev/null | awk -F: '{ s = 0; for (i = 1; i <= NF; i++) s = s * 60 + $i; print s }'
}
prev=$(cpu_seconds); prev=${prev:-0}
while kill -0 "$PID" 2>/dev/null; do
  sleep 1
  now=$(cpu_seconds); [ -z "$now" ] && break
  rss=$(ps -o rss= -p "$PID" 2>/dev/null | tr -d ' ')
  pct=$(awk -v a="$prev" -v b="$now" 'BEGIN { printf "%.1f", (b - a) * 100 }')
  mosquitto_pub -h "$HOST" -t curry/profile/events -m \
    "{\"event\":\"process\",\"app\":\"$LABEL\",\"cpu_pct\":$pct,\"rss_kb\":${rss:-0},\"timestamp_ms\":$(($(date +%s) * 1000))}" 2>/dev/null
  prev=$now
done
wait "$PID"
