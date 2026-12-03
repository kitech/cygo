set -u

# crn_cpu_probe.sh - 定位 corona 周期性高 CPU 热点线程
# 用法:
#   sh scripts/crn_cpu_probe.sh [进程名] [间隔秒] [轮数(0=无限)]
# 示例:
#   sh scripts/crn_cpu_probe.sh corona 5 0
#
# 环境变量:
#   CRN_PROBE_DIR  临时目录(优先)
#   CRN_PROBE_HZ   手动指定 USER_HZ(默认自动探测,再退回100)
#
# comm 参考: crn_procer_1=分发 crn_procer_2=netpoller crn_procer_3/4/5=worker
#            comm 仍为 corona/corona2 的通常是 GC 或主线程

NAME="${1:-corona}"
IV="${2:-5}"
ROUNDS="${3:-0}"

pick_tmpdir() {
    for d in "${CRN_PROBE_DIR:-}" "${TMPDIR:-}" "${TMP:-}" "${PREFIX:-}/tmp" /tmp "$(pwd)"; do
        [ -n "$d" ] || continue
        [ -d "$d" ] || mkdir -p "$d" 2>/dev/null || continue
        [ -w "$d" ] || continue
        echo "$d"
        return 0
    done
    return 1
}
TD="$(pick_tmpdir)" || { echo "找不到可写临时目录，请设 CRN_PROBE_DIR" >&2; exit 1; }

detect_hz() {
    [ -n "${CRN_PROBE_HZ:-}" ] && { echo "$CRN_PROBE_HZ"; return; }
    if command -v getconf >/dev/null 2>&1; then
        hz=$(getconf CLK_TCK 2>/dev/null || true)
        case "$hz" in ''|*[!0-9]*) ;; *) echo "$hz"; return ;; esac
    fi
    echo 100
}
HZ="$(detect_hz)"

find_pid() {
    if command -v pidof >/dev/null 2>&1; then
        p=$(pidof "$NAME" 2>/dev/null | awk '{print $1; exit}')
        [ -n "$p" ] && { echo "$p"; return; }
    fi
    if command -v pgrep >/dev/null 2>&1; then
        p=$(pgrep -x "$NAME" 2>/dev/null | awk '{print $1; exit}')
        [ -n "$p" ] && { echo "$p"; return; }
    fi
    # ps 变体兼容: BusyBox/procps/toybox
    ps -A 2>/dev/null | awk -v n="$NAME" '$NF==n || $1==n {for(i=1;i<=NF;i++) if($i~/^[0-9]+$/){print $i; exit}}' && return
    ps -eo pid,comm 2>/dev/null | awk -v n="$NAME" '$2==n {print $1; exit}'
}

pid="$(find_pid)"
[ -n "${pid:-}" ] || { echo "找不到进程: $NAME" >&2; exit 1; }

echo "pid=$pid hz=$HZ"
if [ -r "/proc/$pid/exe" ]; then echo "exe=$(readlink /proc/$pid/exe 2>/dev/null)"; fi
if [ -r "/proc/$pid/cmdline" ]; then echo -n "cmdline="; tr '\0' ' ' < /proc/$pid/cmdline 2>/dev/null; echo; fi
echo "tmpdir=$TD"
echo "interval=${IV}s rounds=$([ "$ROUNDS" -gt 0 ] 2>/dev/null && echo "$ROUNDS" || echo infinite)"
echo

A="$TD/crn_cpu_a.$$"
B="$TD/crn_cpu_b.$$"
trap 'rm -f "$A" "$B"' EXIT INT TERM

snap() {
    for t in /proc/$pid/task/*; do
        [ -d "$t" ] || continue
        tid=${t##*/}
        statf="$t/stat"
        [ -r "$statf" ] || continue
        comm=$(cat "$t/comm" 2>/dev/null || echo '?')
        line=$(cat "$statf" 2>/dev/null) || continue
        # /proc/pid/stat: pid (comm) state ppid ... utime(14) stime(15) ...
        rest=${line##*) }
        # rest 字段从 state 开始: 1=state ... 12=utime 13=stime
        set -- $rest
        st=${1:-?}
        utime=${12:-0}
        stime=${13:-0}
        case "$utime" in ''|*[!0-9]*) utime=0 ;; esac
        case "$stime" in ''|*[!0-9]*) stime=0 ;; esac
        ticks=$((utime + stime))
        printf '%s\t%s\t%s\t%s\n' "$tid" "$comm" "$st" "$ticks"
    done
}

report() {
    awk -F'\t' -v iv="$IV" -v hz="$HZ" '
        NR==FNR { a[$1]=$4; next }
        {
            d = $4 - a[$1]
            if (d < 0) d = 0
            if (d > 0) {
                printf "%7.1f%%  state=%-2s  %-16s tid=%s\n",
                       d * 100 / (iv * hz), $3, $2, $1
            }
        }
    ' "$A" "$B" | sort -nr | head -10
}

top_fallback() {
    n=0
    while :; do
        echo "===== $(date '+%F %T' 2>/dev/null || date)"
        # 尝试多种 top 语法
        top -H -b -n 1 -p "$pid" 2>/dev/null | head -25 && :
        if [ $? -ne 0 ]; then
            top -H -p "$pid" -n 1 2>/dev/null | head -25 || top -b -n 1 2>/dev/null | head -25 || ps -T -p "$pid" 2>/dev/null || ps -L -p "$pid" 2>/dev/null || ps 2>/dev/null | head -25
        fi
        n=$((n + 1))
        [ "$ROUNDS" -gt 0 ] 2>/dev/null && [ "$n" -ge "$ROUNDS" ] && break
        sleep "$IV"
    done
}

snap > "$A" 2>/dev/null || true
if [ ! -d "/proc/$pid/task" ] || [ ! -s "$A" ]; then
    echo "警告: /proc/$pid/task 不可读，退回 top/ps 采样" >&2
    top_fallback
    exit 0
fi

n=0
while :; do
    snap > "$A"
    sleep "$IV"
    snap > "$B"

    echo "===== $(date '+%F %T' 2>/dev/null || date) (CPU delta over ${IV}s, 100%=1核)"
    report

    if command -v logcat >/dev/null 2>&1; then
        echo "---- log markers:"
        logcat -d -t 300 2>/dev/null \
            | grep -E 'np tick|SWTO|why nil|why not runnable|why grid not exist|netpoller_loop exit|resume recver|yield me sender|no enough mc' \
            | tail -5
    fi

    n=$((n + 1))
    [ "$ROUNDS" -gt 0 ] 2>/dev/null && [ "$n" -ge "$ROUNDS" ] && break
done
