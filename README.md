# Dyalog APL bindings for sqlite3

This repository contains a Dyalog namespace providing bindings to the [sqlite3](https://www.sqlite.org/) embedded database. 

To use it, you need a sqlite3 library. On macOS the bare name works,
because the system ships libsqlite3 in the dyld shared cache:

```apl
lib ← 'libsqlite3.dylib'
```

For a newer sqlite3 from [homebrew](https://brew.sh), use the `opt`
symlink, which tracks upgrades (a versioned `Cellar/...` path goes
stale on the next `brew upgrade`):

```apl
lib ← '/opt/homebrew/opt/sqlite/lib/libsqlite3.dylib'
```

1. Check out this repositiory
    ```
    git clone git@github.com:xpqz/dyalog-sqlite3.git
    ```
1. In the Dyalog session, [link](https://dyalog.github.io/link) the directory of the repository to your workspace,
    ```
    ]create # work/dyalog-sqlite3 ⍝ Modify to match your path
    ```
1. Initialise the sqlite3 bindings. `init` maps the C API with `⎕NA`;
   call it before any of the wrappers, since using one first gives a bare
   `VALUE ERROR` on the unmapped C name:
    ```
    sqlite3.init lib
    ```

You should now be able to use it, for example

```apl
      db ← sqlite3.open ':memory:'
      sh ← sqlite3.prepare_v2(db 'SELECT SQLITE_VERSION()')
      rc ← sqlite3.step sh
      sqlite3.column_text sh 0
3.53.4    ⍝ whatever your libsqlite3 reports
      sqlite3.finalize sh
      sqlite3.close db
```

`sqlite3.table` and its single-row building block `sqlite3.row` are the QoL
concessions beyond the basic API. `table` consumes a live statement handle and
returns the contents as an APL array:

```apl
      db ← sqlite3.open ':memory:'
      sqlite3.exec db 'CREATE TABLE Cars (Id INTEGER PRIMARY KEY, Name TEXT, Price INTEGER)'
      sqlite3.exec db 'INSERT INTO Cars (Name, Price) VALUES (''Audi'', 52642), (''Mercedes'', 57127), (''Skoda'', 9000)'

      sh ← sqlite3.prepare_v2(db 'SELECT * FROM Cars')
      sqlite3.table sh

1  Audi      52642
2  Mercedes  57127
3  Skoda      9000
```

`table` always returns a matrix. With no rows that is a 0-row matrix
with one column per column of the statement, so `⍴` and column indexing
behave on an empty result exactly as they do on any other.

`row` fetches the current row as a vector after a `step` that returns
`SQLITE_ROW`, typed per column. SQL NULL comes back as `⎕NULL`; BLOB comes
back as a byte vector (see Binding parameters below). NULL and an empty
BLOB are indistinguishable from the value alone, so check the column's
type if the difference matters.

## Binding parameters

`sqlite3.bind` binds one value per statement parameter, where the parameter
count is the largest parameter index: `?1, ?1` takes one value, `?1, ?3`
takes three (the unused index 2 must be supplied), and named parameters
(`:x`) count the same way. The sqlite3 type is picked from each value: text
for character data, integer or float for numbers, SQL NULL for `⎕NULL`. A
lone string is a single text value. Integral values within int64 store
exactly as INTEGER (including beyond 2^53 under `⎕FR←1287`); other
numbers store as REAL, magnitudes beyond either range are refused, and
magnitudes below the smallest 64-bit float underflow to `0.0`. Text values, SQL, filenames
and option names may not contain a NUL (`⎕UCS 0`): NUL-terminated
marshalling would silently truncate them, so they are refused instead.

```apl
      db ← sqlite3.open 'stocks.db'
      sqlite3.exec db 'CREATE TABLE IF NOT EXISTS stocks (date TEXT, trans TEXT, symbol TEXT, qty REAL, price REAL)'
      sqlite3.exec db 'INSERT INTO stocks VALUES (''2024-01-22'', ''BUY'', ''AAPL'', 100, 35.14), (''2024-01-22'', ''BUY'', ''DYLG'', 100, 97.12)'

      sh ← sqlite3.prepare_v2(db 'SELECT * FROM stocks WHERE symbol = ?')
      sqlite3.bind sh 'DYLG'
      sqlite3.table sh
 2024-01-22  BUY  DYLG  100 97.12
      sqlite3.finalize sh
      sqlite3.close db
```

`prepare_v2` compiles exactly one statement: input containing a second
statement (or none at all) is an error rather than a silent truncation to
the first. Use `exec` to run multi-statement scripts.

A BLOB is a numeric VECTOR, every element an integer 0…255, never a
scalar (a bare number is always INTEGER/REAL) and never a matrix. Unlike
text, binding ONE blob as the sole value needs an explicit `⊂`:
`bind sh (⊂bytevec)`, since an unenclosed vector already means "one int
parameter per element" and that meaning does not change. Alongside other
values no `⊂` is needed, and `bind sh ('tag' bytevec)` binds the vector as
one blob parameter at the second `?`. Values that have no sqlite3 mapping
(numeric matrices, nested arrays) are errors rather than silent NULLs. A
refused `bind` binds nothing: every value is validated before any is
bound, and bindings from an earlier `bind`/`reset` cycle survive the
refusal. The typed functions `bind_text`, `bind_int`, `bind_int64`,
`bind_double`, `bind_blob` and `bind_null` take an explicit 1-based
parameter index.

## Reusing a statement

`sqlite3.reset` rewinds a statement for another run, and bindings survive.
`sqlite3.clear_bindings` sets all parameters to NULL but does NOT rewind:
rebinding a completed statement is an error (`SQLITE_MISUSE`) until it is
reset, and clear_bindings alone returns `SQLITE_OK` without lifting that.

```apl
      db ← sqlite3.open 'stocks.db'
      sh ← sqlite3.prepare_v2(db 'INSERT INTO stocks VALUES (?, ?, ?, ?, ?)')
      sqlite3.bind sh ('2024-01-23' 'BUY' 'AAPL' 50 34.9)
      rc ← sqlite3.step sh
      sqlite3.reset sh
      sqlite3.bind sh ('2024-01-23' 'SELL' 'DYLG' 25 99.1)
      rc ← sqlite3.step sh
      sqlite3.finalize sh
      sqlite3.close db
```

## Strings

Every string argument is a bare character vector, `compileoption_used`
included, and none may contain a NUL (`⎕UCS 0`): NUL-terminated
marshalling would silently truncate it, so it is refused. This applies to
SQL, filenames, option names and bound text alike. Reads of well-formed
UTF-8 are byte-exact, so TEXT containing NULs written by another tool comes
back intact, though it cannot be re-bound through this API, so such round
trips fail at the write. TEXT that is not valid UTF-8 raises a DOMAIN
ERROR rather than truncating silently. A SQL NULL reads back from
`column_text` as `''`, indistinguishable from empty text, so use
`column_type` (as `row` and `table` do) when the difference matters.

## Status results

Functions whose result is a status code return it shyly: a bare call
prints nothing, and callers who want the code assign it or prefix with
`⊢`. They are `bind` and the `bind_*` family, `finalize`, `reset`,
`clear_bindings`, `busy_timeout` and `extended_result_codes`. `step`
returns `SQLITE_ROW`/`SQLITE_DONE` (displayed; assign it as the examples
do) and signals any error rc, a first-hand fault nothing else reports,
with sqlite3's own explanation in the message. A REAL column holding
`±Inf` cannot become an APL number; the error names it, and
`CAST(x AS TEXT)` reads it.

An error message names the `SQLITE_*` symbol for the result code. When
extended result codes are enabled the symbol is the primary code's, with
the extended number after it, as in
`SQLITE_CONSTRAINT (2067): UNIQUE constraint failed: t.i`.

## NOTE: THIS IS C!

This tracks the underlying API closely. The values returned by, for example, `prepare_v2` are essentially C pointers. No attempts have been made to protect the APL user from the sharp edges this entails: you need to free up resources you're done with (with `finalize` and `close`). If you free a resource that's already been freed, Bad Things may happen.