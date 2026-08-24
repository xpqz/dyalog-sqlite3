#!/usr/bin/env bash
# Run the sqlite3 binding test suite under dyalogscript.
#
# This is the SECONDARY route, for hooks and CI where no session is running.
# Day-to-day work uses the live VS Code session instead — it keeps the ⎕NA
# bindings and open handles alive between calls, which this route cannot.
#
# dyalogscript always exits 0 — even on an uncaught APL error — so the verdict
# is read off stdout. A missing sentinel is treated as a failure, which is what
# catches a run that died halfway through.
set -uo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
dyalogscript="${DYALOGSCRIPT:-/usr/local/bin/dyalogscript}"

if [ ! -x "$dyalogscript" ]; then
    echo "no dyalogscript at $dyalogscript (override with \$DYALOGSCRIPT)" >&2
    exit 2
fi

# T.Lib resolves the library; only pass one through if the caller pinned it.
[ -n "${SQLITE3_LIB:-}" ] && export SQLITE3_LIB
export SQLITE_APL_ROOT="$root"

# ⎕← emits CR, not LF; without the translation every line-oriented match below
# would see the whole run as a single line and quietly find nothing.
out=$("$dyalogscript" "$root/tests/run.apls" 2>&1 | tr '\r' '\n')
printf '%s\n' "$out"

verdict=$(printf '%s\n' "$out" | grep -o 'TESTS-RESULT total=[0-9]* failed=[0-9]*' | tail -1)
if [ -z "$verdict" ]; then
    echo "FAIL: suite did not run to completion (no TESTS-RESULT line)" >&2
    exit 1
fi

total=${verdict#*total=}; total=${total%% *}
failed=${verdict##*failed=}
if [ "$failed" != 0 ]; then
    echo "FAIL: $failed of $total tests failed" >&2
    exit 1
fi
echo "OK: $total tests passed"
