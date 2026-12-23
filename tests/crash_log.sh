#!/bin/bash
# crash_log.sh — a record on disk of what was running when the whole computer crashed.
#
# Each line is forced to the disk (fsync) BEFORE the thing it names starts. An ordinary
# write can stay in memory for minutes (ext4 with commit=600), and is lost in a crash.
#
#   crash_log.sh --log FILE run NAME COMMAND [ARGS...]   START line, run, END line
#   crash_log.sh --log FILE step TEXT                    one STEP line
#   crash_log.sh --log FILE monitor [SECONDS]            a STAT line every SECONDS (1)
#   crash_log.sh --log FILE report                       what had not ended, per boot
#
# FILE may also come from CURRY_TEST_CRASH_LOG. `run` sets that variable and
# CURRY_TEST_CRASH_LOGGER for COMMAND, so that a test can log its own steps
# (tests/test_rpi.scm does). With neither, `run` only runs COMMAND.
#
# For every ctest test: cmake -B build -DCURRY_TEST_CRASH_LOG=$HOME/curry-crash.log
# FILE must be on a real disk, not in /tmp or another directory kept in memory. Linux only.

log=${CURRY_TEST_CRASH_LOG:-}
if [ "$1" = --log ]; then log=$2; shift 2; fi
verb=$1; shift

boot=$(cut -c1-8 /proc/sys/kernel/random/boot_id 2>/dev/null || echo unknown)

# line KIND ID TEXT: append in one write, then fsync the file
line() {
    printf '%s %s %s %s %s\n' "$(date '+%F %T.%3N')" "$boot" "$1" "$2" "$3" >> "$log" || return 1
    sync "$log"
}

case $verb in
run)
    name=$1; shift
    [ -n "$log" ] || exec "$@"
    export CURRY_TEST_CRASH_LOG=$log CURRY_TEST_CRASH_LOGGER=$(realpath "$0") CURRY_TEST_CRASH_ID=$$
    # A crash can leave a program that was just built as an empty file, and a shell runs
    # an empty file as an empty script: exit 0, a false pass.
    program=$(command -v -- "$1")
    if [ -z "$program" ] || [ ! -s "$program" ]; then
        echo "crash_log: $1 is missing or empty; build it again" >&2; exit 98
    fi
    # The program under test may be an argument of another script.
    for a in "$@"; do
        if [ -f "$a" ] && [ -x "$a" ] && [ ! -s "$a" ]; then
            echo "crash_log: $a is empty; build it again" >&2; exit 98
        fi
    done
    # Without the record the run is worth nothing: do not start.
    line START $$ "$name :: $*" || { echo "crash_log: cannot write $log" >&2; exit 99; }
    "$@"
    rc=$?
    line END $$ "$name :: exit $rc"
    exit $rc ;;
step)
    [ -n "$log" ] || exit 0
    line STEP "${CURRY_TEST_CRASH_ID:--}" "$*" ;;
monitor)
    [ -n "$log" ] || { echo "crash_log: no log file given" >&2; exit 2; }
    while :; do
        t=$(cat /sys/class/thermal/thermal_zone*/temp 2>/dev/null | sort -n | tail -1)
        fan=$(cat /sys/class/hwmon/hwmon*/pwm1 2>/dev/null | head -1)
        mhz=$(cat /sys/devices/system/cpu/cpufreq/policy*/scaling_cur_freq 2>/dev/null | awk '{printf "%s%d", s, $1/1000; s="/"}')
        mem=$(awk '/^MemAvailable/ {a=$2} /^SwapFree/ {s=$2} END {printf "mem=%dM swapfree=%dM", a/1024, s/1024}' /proc/meminfo)
        line STAT - "temp=$((${t:-0} / 1000))C fan=${fan:-?} mhz=${mhz:-?} load=$(cut -d' ' -f1 /proc/loadavg) $mem" || exit 1
        sleep "${1:-1}"
    done ;;
report)
    # Fields: date time boot kind id text...
    awk '
        { b = $3; if (!(b in seen)) { seen[b] = 1; order[++n] = b } last[b] = $1 " " $2 }
        $4 == "START" { delete step[b, $5]; open[b, $5] = $0; ids[b] = ids[b] " " $5 }
        $4 == "END"   { delete open[b, $5] }
        $4 == "STEP"  { step[b, $5] = $0 }
        $4 == "STAT"  { stat[b] = $0; k = ++ns[b]; ring[b, k] = $0 }
        END {
            for (i = 1; i <= n; i++) {
                b = order[i]
                printf "== boot %s, last line %s\n", b, last[b]
                m = split(ids[b], a, " "); found = 0
                for (j = 1; j <= m; j++) if ((b, a[j]) in open) {
                    print "  not ended: " open[b, a[j]]; found = 1
                    if ((b, a[j]) in step) print "    last step: " step[b, a[j]]
                    delete open[b, a[j]]
                }
                if (!found) print "  everything that started also ended"
                for (k = ns[b] - 4; k <= ns[b]; k++) if (k > 0) print "  " ring[b, k]
            }
            print "(A test stopped by its time limit also shows as not ended.)"
        }' "$log" ;;
*)
    sed -n '2,20p' "$0"; exit 2 ;;
esac
