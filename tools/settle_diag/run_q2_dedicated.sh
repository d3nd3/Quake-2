#!/usr/bin/env bash
# Build Q2 with in-tree tickpace and run dedicated-server autotests.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SCRIPT_DIR="$(dirname "$0")"
EXE="$ROOT/q2ded"
RESULT="$ROOT/tickpace_autotest.result"

"$SCRIPT_DIR/build_q2ded.sh"

run_case() {
	local name="$1" broken="$2" secs="$3"
	rm -f "$RESULT"
	cd "$ROOT"
	timeout "$((secs + 30))" "$EXE" \
		+set dedicated 1 \
		+set nostdout 0 \
		+set _tickpace 1 \
		+set _tickpace_settle 1 \
		+set _tickpace_broken "$broken" \
		+set _tickpace_winloop 1 \
		+set _tickpace_autotest 1 \
		+set _tickpace_autotest_secs "$secs" \
		+set deathmatch 1 \
		+map demo1 \
		>/tmp/tickpace_q2.log 2>&1 || true
	test -f "$RESULT" || { echo "FAIL $name: no result file"; tail -30 /tmp/tickpace_q2.log; return 1; }
	echo "=== $name ==="
	cat "$RESULT"
}

echo "building settle_diag simulators..."
cd "$ROOT/tools/settle_diag"
./run.sh

echo "running Q2 dedicated autotests..."
run_case "fixed_15s" 0 15
saved_fixed=$(grep '^saved=' "$RESULT" | cut -d= -f2)
run_case "broken_15s" 1 15
saved_broken=$(grep '^saved=' "$RESULT" | cut -d= -f2)

# broken Pre++ inflates saved vs fixed on same workload
if [[ "$saved_broken" -le "$saved_fixed" ]]; then
	echo "FAIL: broken saved ($saved_broken) should exceed fixed ($saved_fixed)"
	exit 1
fi

# realistic SoF workload: low saved rate (not per-sub-tick drain inflation)
if [[ "$saved_fixed" -gt 40 ]]; then
	echo "FAIL: fixed saved ($saved_fixed) too high for realistic workload"
	exit 1
fi

echo "PASS Q2 dedicated: fixed saved=$saved_fixed broken saved=$saved_broken"
