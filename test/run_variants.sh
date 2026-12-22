#!/usr/bin/env bash
#
# run_variants.sh - tests each variant, then measures the ones that pass.
#
#   test/run_variants.sh                                         tests only
#   test/run_variants.sh <load_file> <run_file> <threads> <keys> tests, then ycsb
#
# Environment:
#   VARIANTS="baseline hints"  variants to use (default: all)
#   TEST_THREADS=8             threads for the correctness tests
#   TEST_TIMEOUT=300           seconds before a test counts as failed
# Makefile options such as STATS=0 also work and apply to every variant.
#
# Each variant is tested in two builds: CONFIG=small DEBUG=1 (few entries per
# node, so splits are common, and assertions on) and the build that is measured.

set -u
cd "$(dirname "$0")/.." || exit 2

usage() { sed -n '3,15p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }

[ $# -eq 0 ] || [ $# -eq 4 ] || usage
if [ $# -eq 4 ]; then
    for f in "$1" "$2"; do
        [ -s "$f" ] || { echo "error: workload file '$f' is missing or empty" >&2; exit 2; }
    done
    for n in "$3" "$4"; do
        [[ $n =~ ^[1-9][0-9]*$ ]] || { echo "error: '$n' must be a positive number" >&2; exit 2; }
    done
fi
command -v go >/dev/null || { echo "error: go is needed for the linearizability test" >&2; exit 2; }

if [ -z "${VARIANTS:-}" ]; then
    VARIANTS=baseline
    for f in include/layout/*.h; do
        name=$(basename "$f" .h)
        [ "$name" = baseline ] || VARIANTS+=" $name"
    done
    for d in variants/*/; do
        [ -d "$d" ] && VARIANTS+=" $(basename "$d")"
    done
fi

THREADS=${TEST_THREADS:-8}
LIMIT=${TEST_TIMEOUT:-300}
OUT=results/$(date +%Y%m%d-%H%M%S)
mkdir -p "$OUT" || exit 2
echo "logs: $OUT/"

# step <variant> <name> <command...>: runs one test, keeps its output in a log.
step() {
    local variant=$1 name=$2 log="$OUT/$1.$2.log" start=$SECONDS status
    shift 2
    timeout "$LIMIT" "$@" >"$log" 2>&1
    status=$?
    if [ $status -eq 0 ]; then
        local note=
        grep -q 'verdict=Unknown' "$log" && note="  (some rounds not decided in time)"
        printf '  %-28s PASS  %3ds%s\n' "$name" $((SECONDS - start)) "$note"
        return 0
    fi
    [ $status -eq 124 ] && echo "timeout after $LIMIT s" >>"$log"
    printf '  %-28s FAIL  see %s\n' "$name" "$log"
    grep -E 'FAIL|rror|ssert|^timeout after' "$log" | head -3 | sed 's/^/      /'
    return 1
}

# check <variant> <small|default> <0|1 for DEBUG>: builds and runs every test that applies.
check() {
    local v=$1 config=$2 debug=$3 dir failed=0
    local opts=(VARIANT="$v" CONFIG="$config" DEBUG="$debug")
    export DEBUG=$debug     # linearcheck builds the library with the same options

    step "$v" "$config-build" make -j"$(nproc)" "${opts[@]}" || return 1
    dir=$(make -s "${opts[@]}" print-BUILD_DIR)

    step "$v" "$config-test_api" "$dir/test_api" "$THREADS" || failed=1
    step "$v" "$config-test_bsl" "$dir/test_bsl" "$THREADS" || failed=1
    step "$v" "$config-linearcheck" make -C linearcheck VARIANT="$v" CONFIG="$config" || failed=1
    if [ "$(make -s "${opts[@]}" print-NODE_TEST)" = 1 ]; then
        step "$v" "$config-test_layout" "$dir/test_layout" || failed=1
    else
        printf '  %-28s skipped (NODE_TEST = 0)\n' "$config-test_layout"
    fi
    return $failed
}

passed=() rejected=()
for v in $VARIANTS; do
    echo "== $v"
    ok=1
    check "$v" small 1 || ok=0
    check "$v" default 0 || ok=0
    if [ $ok = 1 ]; then passed+=("$v"); else rejected+=("$v"); fi
done

if [ $# -eq 4 ] && [ ${#passed[@]} -gt 0 ]; then
    csv=$OUT/results.csv
    echo "variant,threads,load_ops_per_us,run_ops_per_us,load_vs_baseline,run_vs_baseline" >"$csv"
    base_load= base_run=
    # baseline first, so that every other row can be compared with it
    ordered=()
    for v in "${passed[@]}"; do [ "$v" = baseline ] && ordered=(baseline); done
    for v in "${passed[@]}"; do [ "$v" = baseline ] || ordered+=("$v"); done

    echo "== speed: $1, $2, $3 threads, $4 keys"
    for v in "${ordered[@]}"; do
        log=$OUT/$v.ycsb.log
        dir=$(make -s VARIANT="$v" DEBUG=0 print-BUILD_DIR)
        echo "  measuring $v"
        "$dir/ycsb" "$@" >"$log" 2>&1
        status=$?
        load=$(awk '/^Median Load throughput/ {print $(NF-1)}' "$log")
        run=$(awk '/^Median Run throughput/ {print $(NF-1)}' "$log")
        if [ $status -ne 0 ] || [ -z "$load" ] || [ -z "$run" ]; then
            echo "  $v: ycsb FAILED, see $log"
            rejected+=("$v")
            continue
        fi
        [ "$v" = baseline ] && base_load=$load base_run=$run
        awk -v v="$v" -v t="$3" -v l="$load" -v r="$run" -v bl="$base_load" -v br="$base_run" 'BEGIN {
            printf "%s,%s,%s,%s,%s,%s\n", v, t, l, r,
                   (bl > 0 ? sprintf("%.3f", l / bl) : ""), (br > 0 ? sprintf("%.3f", r / br) : "") }' >>"$csv"
    done
    echo
    awk -F, 'NR == 1 { printf "%-16s %12s %12s %10s %10s\n", "variant", "load ops/us", "run ops/us", "load", "run"; next }
             { printf "%-16s %12.3f %12.3f %10s %10s\n", $1, $3, $4, ($5 == "" ? "-" : $5 "x"), ($6 == "" ? "-" : $6 "x") }' "$csv"
    echo "(load and run columns on the right are relative to baseline)   $csv"
fi

echo
echo "passed:   ${passed[*]:-none}"
echo "rejected: ${rejected[*]:-none}"
[ ${#rejected[@]} -eq 0 ]
