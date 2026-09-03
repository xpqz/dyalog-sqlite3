#!/usr/bin/env bash
# Build the C shim into c/libsqlite3apl.dylib.
#
# The shim MUST link against the same libsqlite3 the APL side binds. Two
# instances of the library in one process means a sqlite3 object made by one
# is handed to the other, and that is a syserror, not a diagnosable error.
# T.Run passes the library it resolved in $SQLITE3_LIB; the default here
# matches tests/harness.apln's own fallback, so the two still agree when this
# is run by hand.
#
# No staleness check: the compile takes about 50 ms, and a dylib built from a
# source the tree no longer has is precisely the bug the suite exists to catch.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
src="$root/c/sqlite3apl.c"
out="$root/c/libsqlite3apl.dylib"

lib="${SQLITE3_LIB:-/opt/homebrew/opt/sqlite/lib/libsqlite3.dylib}"

# Remove the old dylib first, so a failed compile leaves nothing behind. A
# surviving one links the right libsqlite3, so init's shared-instance check
# cannot see that it is stale.
rm -f "$out"

if [ -f "$lib" ]; then
    cc -dynamiclib -O2 -Wall -Wextra -fPIC -o "$out" "$src" "$lib"
else
    # macOS ships libsqlite3 in the dyld shared cache, where there is no file
    # to link against; -lsqlite3 resolves it from the SDK, which is the copy
    # ⎕NA gets from the bare name.
    cc -dynamiclib -O2 -Wall -Wextra -fPIC -o "$out" "$src" -lsqlite3
fi
