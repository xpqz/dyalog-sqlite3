# Dyalog APL bindings for sqlite3

This repository contains a Dyalog namespace providing bindings to the [sqlite3](https://www.sqlite.org/) embedded database. 

To use it, you need a sqlite3 library, version 3.34.0 or later: `init`
binds `sqlite3_txn_state`, which older libraries lack. With the C shim
the library must be 3.44.0 or later, and `init` refuses an older one. On macOS the bare
name works, because the system ships libsqlite3 in the dyld shared cache:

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
1. Optionally build the C shim. `⎕NA` cannot express a function pointer
   that outlives the call that received it, which is what sqlite3 stores
   for a callback, so a small shim under `c/` holds it. It is needed for
   the callback features (user-defined and aggregate SQL functions,
   registered busy handlers, the change hooks, collations,
   authorizers and virtual tables) and for
   `db_config`
   and `enable_load_extension`, whose C function takes a variable
   argument list. Every other part of the binding works without it. The
   shim needs sqlite3 3.44.0 or later, for `sqlite3_set_clientdata`.
   The shim links against the libsqlite3
   named in `SQLITE3_LIB`, defaulting to the Homebrew copy, and that must
   be the same library you pass to `init`, because two instances of
   libsqlite3 in one process would hand a database object made by one to
   the other:
    ```
    scripts/build-shim.sh                       # Homebrew libsqlite3
    SQLITE3_LIB=libsqlite3.dylib scripts/build-shim.sh   # the system copy
    ```
1. Initialise the sqlite3 bindings. `init` maps the C API with `⎕NA`;
   call it before any of the wrappers, since using one first gives a bare
   `VALUE ERROR` on the unmapped C name. It takes either the library
   alone, or the library and the shim:
    ```
    lib  ← '/opt/homebrew/opt/sqlite/lib/libsqlite3.dylib'
    shim ← '/path/to/dyalog-sqlite3/c/libsqlite3apl.dylib'

    sqlite3.init lib          ⍝ no shim: what needs it refuses
    sqlite3.init lib shim     ⍝ with the shim: callbacks available
    ```
   Given the library alone, `create_function`, `create_aggregate`,
   `delete_function`, `busy_handler`, `delete_busy_handler`, the three
   `*_hook` calls, their three `delete_*_hook` counterparts,
   `busy_exec`, `create_collation`, `delete_collation`,
   `create_module`, `delete_module`, `set_authorizer`, `delete_authorizer`, `db_config` and
   `enable_load_extension` each signal a
   caller fault naming the shim.
   `sqlite3.has_shim` is 1 when a shim is loaded.

   `lib` must be the library the shim was built against. `init` checks
   this and refuses with a message naming both versions, leaving the
   bindings usable without the shim.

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

## Opening with explicit flags

`sqlite3.open` is `sqlite3_open`: it always opens read-write and always
creates the file when it is missing, so a mistyped filename gives you an
empty database rather than an error. `sqlite3.open_v2` takes explicit
flags, and optionally a VFS name:

```apl
      db ← sqlite3.open_v2 'stocks.db' sqlite3.SQLITE_OPEN_READONLY
      db ← sqlite3.open_v2 'stocks.db' (sqlite3.SQLITE_OPEN_READWRITE+sqlite3.SQLITE_OPEN_CREATE)
      db ← sqlite3.open_v2 'stocks.db' sqlite3.SQLITE_OPEN_READONLY 'unix'
```

Exactly one access mode is required: `SQLITE_OPEN_READONLY`,
`SQLITE_OPEN_READWRITE`, or `SQLITE_OPEN_READWRITE` combined with
`SQLITE_OPEN_CREATE`. Without `SQLITE_OPEN_CREATE` a missing file gives
`SQLITE_CANTOPEN` instead of a new database, and a write through a
read-only connection gives `SQLITE_READONLY`.

The optional flags are `SQLITE_OPEN_URI`, `SQLITE_OPEN_MEMORY`,
`SQLITE_OPEN_NOMUTEX`, `SQLITE_OPEN_FULLMUTEX`,
`SQLITE_OPEN_SHAREDCACHE`, `SQLITE_OPEN_PRIVATECACHE`,
`SQLITE_OPEN_NOFOLLOW` and `SQLITE_OPEN_EXRESCODE`. The remaining
`SQLITE_OPEN_*` values belong to the VFS layer, not to an application, and
are not exposed.

Leaving the VFS name out uses the default one. A name sqlite3 does not
know is an error that names it.

## User-defined SQL functions

`create_function` registers an APL function as a SQL function on a
connection. Unlike `busy_exec`'s operand it stays registered — until
`delete_function`, or until the connection closes — and is callable from
any later `exec` or `prepare_v2`/`step` on that connection.

```apl
      db ← sqlite3.open ':memory:'
      sqlite3.exec db 'CREATE TABLE t (s TEXT)'
      sqlite3.exec db 'INSERT INTO t VALUES (''hello''), (''world'')'

      Rev ← {⌽⊃⍵}
      sqlite3.create_function db 'aplrev' 1 'Rev'

      sh ← sqlite3.prepare_v2(db 'SELECT aplrev(s) FROM t')
      sqlite3.table sh
 olleh
 dlrow
```

The arguments are `(db name nargs fn)`:

- `name` is the SQL name, `nargs` the SQL arity — or `¯1` for any arity.
- `fn` is a character vector: an **APL expression, evaluated in the
  caller's namespace**. A function name is the usual case; an inline dfn
  (`'{⌽⊃⍵}'`) and a primitive both work too. It is an expression rather
  than an operator's operand because nothing of the registering call
  survives it — Dyalog's callback trampoline dies with the `⎕NA` call
  that created it — and it is resolved afresh on every invocation, so
  editing the APL function takes effect without re-registering. The
  other side of that: the function may only reach names that are still
  live when SQL calls it, so a local of whatever registered it is gone.
  `create_function` also **evaluates the expression once, there and
  then**, so that a typo is refused at registration rather than during
  some later query — which means a niladic function is called by the
  check and then refused, having evaluated to a value rather than to a
  function.

The APL function is called **monadically with a vector of `nargs`
argument values**, whatever the arity — a one-argument function gets a
one-element vector, not a scalar — and its result becomes the SQL value.
Values cross by the same type rules the rest of the binding uses:
arguments as `row` would give them for a column, results as `bind` would
take them for a parameter, `⎕NULL` for SQL NULL either way. In
particular a numeric vector result is one BLOB, not a list, and a
character vector is TEXT.

`delete_function db name nargs` unregisters. It is sqlite3's own idiom
— `create_function` with a null implementation — so it *shadows* rather
than removes: it takes the name and arity out of use without uncovering
anything that name might otherwise resolve to. Deleting a built-in
succeeds, and so does deleting one arity of a name you also registered
variadically; in both cases the next call reports whatever SQL says
about the missing function (`no such function`, or `wrong number of
arguments`) rather than falling back.

Four things worth knowing:

- **A function is only callable through this binding's own `exec`,
  `step` and `busy_exec`.** Those three supply the interpreter
  trampoline for the duration of their call. Reached any other way — the
  raw `sqlite3_exec` binding, say — sqlite3 reports
  `no live APL relay` rather than crashing. This holds inside a user
  function too: SQL run from one must go through `exec`/`step`/
  `busy_exec`, and a nested call through the raw bindings is refused the
  same way.
- **An error inside the function aborts the statement**, and reaches the
  caller with its own `⎕EN` and message rather than a generic
  `SQLITE_ERROR`. A `VALUE ERROR` in your function arrives as a
  `VALUE ERROR`.
- **The function is not registered as `SQLITE_DETERMINISTIC`**,
  deliberately: it resolves its expression on every invocation and may
  read APL state that changes between rows, so sqlite3 must not hoist a
  constant-argument call out of the row loop. The price is that sqlite3
  refuses an APL function in the three places it requires determinism —
  an expression index, a generated column, and a partial index's `WHERE`
  clause. `CHECK` constraints, `DEFAULT` values, views and triggers are
  all fine.
- **The function may use the connection its statement is running on**,
  and may run SQL of its own, including SQL that calls user functions.
  A busy handler may not, whether it came from `busy_exec` or from
  `busy_handler`, and neither may a change hook (`update_hook`,
  `commit_hook`, `rollback_hook`): that restriction is sqlite3's, not
  this binding's.

## Aggregate SQL functions

`create_aggregate` registers a pair of APL functions as a SQL aggregate —
a `SUM`-shaped function, called once per row and once at the end. It
follows `create_function` in every respect that is not about state.

```apl
      db ← sqlite3.open ':memory:'
      sqlite3.exec db 'CREATE TABLE t (i INTEGER)'
      sqlite3.exec db 'INSERT INTO t VALUES (1), (2), (3), (4)'

      Step  ← {⍺≡⎕NULL: ⊃⍵ ⋄ ⍺+⊃⍵}
      Final ← {⍵}
      sqlite3.create_aggregate db 'aplsum' 1 'Step' 'Final'

      sh ← sqlite3.prepare_v2(db 'SELECT aplsum(i) FROM t')
      sqlite3.table sh
10
```

The arguments are `(db name nargs step final)`. `name` and `nargs` are
`create_function`'s, and `step` and `final` are APL expressions resolved
in the caller's namespace on every invocation, exactly as `fn` is there
and for the same reasons.

The contract is one accumulator handed along:

- **`step` is called dyadically** — the accumulator on the left, the
  vector of `nargs` argument values on the right — and returns the new
  accumulator.
- **`final` is called monadically** with the last accumulator, and its
  result becomes the SQL value, under the same type rules a scalar
  function's result follows.
- **The accumulator starts as `⎕NULL`.** So does the value `final`
  receives when the aggregate matched no rows at all, which is the only
  thing it is handed then — `{⍵}` therefore behaves like sqlite3's own
  `sum()`, and a `count()`-shaped aggregate wants
  `{⍵≡⎕NULL: 0 ⋄ ⍵}`.

`⎕NULL` rather than `0` or `⍬` because a `step` that forgets its
first-row case then fails loudly: `⎕NULL+3` is a `DOMAIN ERROR`, where
`⍬+3` is `⍬` and would quietly swallow every row. One consequence worth
knowing: a `step` that RETURNS `⎕NULL` cannot be told from one that has
not started, and the next row sees `⎕NULL` again.

The accumulator itself is an ordinary APL value and never crosses into
C, so it is not bound by the type rules a *result* is — a nested array,
a namespace reference, anything. Only what `final` returns has to be a
value sqlite3 can hold.

Two more things:

- **A failure in either function aborts the statement** and reaches the
  caller with its own `⎕EN` and message. When `step` fails, `final` is
  **not** run: sqlite3 unwinds the aggregate, and running the final
  function then would replace the real diagnostic with whatever the
  cleanup produced.
- `reset` and `finalize` release an aggregate that is still
  accumulating, without running `final`. A statement can be abandoned in
  that state when a trigger body stopped by `RAISE(IGNORE)` leaves an
  aggregate unfinished and the statement has `RETURNING`. Stepped to
  `SQLITE_DONE` instead, or run through `exec`, the same aggregate gets
  its `final`, on what it had accumulated.
- **`delete_function db name nargs` unregisters an aggregate** exactly as
  it unregisters a scalar function; there is no separate call. An
  aggregate cannot be used as a *window* function — sqlite3 refuses that
  with `may not be used as a window function`, because window functions
  are a different registration this binding does not make.

## Busy handlers

`busy_exec` runs a statement with an APL busy handler installed for the
duration of the call. It is an operator: the handler is the operand, so
it is written where the caller lives and keeps that scope.

```apl
      ⍝ retry up to three times, then give up
      (rc calls) ← ({⍵<3} sqlite3.busy_exec) db 'BEGIN IMMEDIATE'
```

The handler is called with sqlite3's retry count and returns a number —
nonzero to retry, 0 to give up. The result is the statement's result
code and the number of times the handler ran. `SQLITE_BUSY` comes back
as data, since it is the handler's own answer; any other failing code
signals.

The operand is installed only for that one call, and an *operand* cannot
be left registered for later use: Dyalog's callback trampoline is alive
only while the `⎕NA` call that created it is on the stack. For a handler
that stays registered, see the next section — it takes an APL
*expression* rather than an operand, for exactly that reason.

Three consequences worth knowing:

- `busy_exec` restores what it displaced. A handler registered through
  `busy_handler` is put back afterwards, and so is a `busy_timeout`.
  sqlite3 implements a timeout as a busy handler and offers no way to read
  one back, so this binding records the millisecond count when you set it
  and re-applies that.
- An error signalled inside the handler is caught, answered as "give
  up", and re-signalled to the caller of `busy_exec` once control is
  back in APL.
- The handler must not use the connection the statement is running on.
  sqlite3 says a busy handler is not re-entrant and that touching its
  own connection is undefined behaviour; in practice sqlite3 stops
  asking, so the handler runs once and the caller sees `SQLITE_BUSY`
  with a count of 1 — indistinguishable from the handler giving up.
  Nesting `busy_exec` on the same connection has the same effect. A
  different connection is fine.

## Registered busy handlers

`busy_handler` registers an APL busy handler on a connection and leaves
it there. It fires on any later contended statement run through this
binding's `exec` or `step` — which is what `busy_exec`'s operand cannot
do.

```apl
      ⍝ log every retry, give up after three
      Retries ← ⍬
      Backoff ← {Retries,←⍵ ⋄ ⍵<3}
      sqlite3.busy_handler db 'Backoff'
```

That is the whole registration; `Backoff` is now this connection's busy
handler until `delete_busy_handler db`, a `busy_timeout`, or `close`. On
a contended statement it runs once per retry, and when it answers 0 the
statement gives up — so `exec` (or `step`) signals `SQLITE_BUSY` with
sqlite3's own message, which you trap in your own code if you mean to
carry on, and `Retries` is left holding `0 1 2 3`.

`fn` is an APL **expression** — a function name, an inline dfn, a
primitive — evaluated in the caller's namespace, and resolved again on
every invocation, so redefining the function takes effect without
re-registering. It is an expression rather than an operand because
nothing of the registering call survives it. It is called monadically
with sqlite3's retry count and returns a number: nonzero to retry, 0 to
give up. A bad expression is refused at registration, with a message
naming it; note that the check *evaluates* the expression, so
registering a niladic function calls it.

What to know:

- **The handler only fires for statements run through `exec` and
  `step`.** Those supply the interpreter trampoline for the duration of
  their call. A contended statement reached any other way — the raw
  `sqlite3_exec` binding, or `prepare_v2` — finds no live relay, so
  sqlite3 gives up and reports `SQLITE_BUSY` exactly as it would with no
  handler registered. See "Change notification hooks" for the same
  limitation on `update_hook`, `commit_hook` and `rollback_hook`.
- **A `busy_exec` on the same connection takes over for its own call.**
  Its operand handles that statement's contention, the registered
  handler does not fire, and the registration is put back afterwards.
  `busy_exec` does not otherwise help: it leaves no trampoline a nested
  handler could use, so SQL run from inside any callback reaches this
  handler only by going through `exec` or `step` itself.
- **One handler per connection, and three ways to set one.** sqlite3
  holds a single busy handler, so `busy_handler`, `busy_timeout` and
  `busy_exec` all compete for it. The rules, measured:

  | You do | What happens |
  |---|---|
  | `busy_handler`, then `busy_exec` on the same connection | the operand handles that call, the registered handler does not fire, and it is restored afterwards |
  | `busy_handler`, then `busy_timeout` | the timeout wins and the registration is dropped; a later `busy_exec` restores the timeout, not the handler |
  | `busy_timeout`, then `busy_handler` | the handler wins; the timeout is gone |
  | `busy_timeout db 0` (or negative) | neither a timeout nor a handler is left |
  | `delete_busy_handler` | neither, and it clears a timeout too — it is the same C call sqlite3 offers for both |

  Setting either through the raw `sqlite3_*` bindings is outside this
  bookkeeping and not tracked.
- **An error inside the handler** is caught, answered as "give up", and
  re-signalled to the caller of whichever `exec`/`step`/`busy_exec` was
  running, with its own `⎕EN` and message.
- **The handler must not use the connection its statement is running
  on** — the same sqlite3 restriction `busy_exec`'s operand has, and
  sqlite3 calls breaking it undefined behaviour. A different connection
  is fine, including SQL that calls user functions, provided it goes
  through `exec`/`step`/`busy_exec`.

  Worth knowing what breaking it looks like, because it is not always
  the quiet single call the section above describes: re-registering on
  the running connection resets sqlite3's retry counter, so a handler
  passed `0 1 1 1 1…` instead of `0 1 2 3 4…` never reaches a
  give-up condition that counts retries — and both examples here count
  retries. Measured: no verdict in 240 s.
- `close` drops the registration, as it drops user functions.

## Change notification hooks

`update_hook`, `commit_hook` and `rollback_hook` each register an APL
function on a connection, called by sqlite3 as it changes rows, and
as it commits or rolls back a transaction.

```apl
      db ← sqlite3.open ':memory:'
      sqlite3.exec db 'CREATE TABLE t (s TEXT)'

      Log ← ⍬
      Record ← {Log,←⊂⍵ ⋄ 0}
      sqlite3.update_hook db 'Record'
      sqlite3.exec db 'INSERT INTO t VALUES (''hello'')'
      Log
18  main  t  1
```

`fn` is an APL **expression**, evaluated in the caller's namespace and
resolved again on every invocation. `delete_update_hook`,
`delete_commit_hook` and `delete_rollback_hook` unregister. `close`
drops all three.

Each hook is called **monadically**:

- `update_hook` gets a four-item vector `(op schema table rowid)`.
  `op` is `SQLITE_INSERT`, `SQLITE_UPDATE` or `SQLITE_DELETE`; `schema`
  and `table` are character vectors (a TEMP table reports `'temp'`);
  `rowid` is the affected row's rowid (for an UPDATE that changes it,
  the value after the change), signed, exact past 2\*53. Fires once per
  row, including rows a TRIGGER writes. Silent
  for a `WITHOUT ROWID` table, for `INSERT OR REPLACE`'s conflict
  deletions, for `sqlite_sequence`'s own write, and for `DELETE FROM t`
  with no `WHERE` (sqlite3's truncate optimisation). **Fire-and-forget**:
  the underlying C callback is `void`. Nothing the hook answers, or
  signals, stops the row landing.
- `commit_hook` gets the connection handle. Its answer is the one
  hook here that steers sqlite3: a **nonzero** result converts the
  COMMIT into a ROLLBACK (reported as `SQLITE_CONSTRAINT`, extended code
  `SQLITE_CONSTRAINT_COMMITHOOK`), `0` allows it. Asked before every
  commit a write makes, including a bare autocommit statement. **Not**
  asked for a read-only transaction, and **not** asked when a write
  statement is abandoned by `reset`/`finalize` rather than completed
  (see below). **A signal inside the hook vetoes**, the same as
  answering nonzero, and is reported to the caller with its own `⎕EN`
  and message rather than a generic `SQLITE_ERROR`.
- `rollback_hook` gets the connection handle and is fire-and-forget,
  like `update_hook`. Fires on an explicit `ROLLBACK`, on an implicit
  one (a constraint conflict inside `INSERT OR ROLLBACK`), and on the
  rollback a `commit_hook` veto causes.

What to know:

- **A hook only fires for a statement run through this binding's `exec`,
  `step` or `busy_exec`.** A commit that completes when a write
  statement is abandoned (`reset` or `finalize` without running it to
  `SQLITE_DONE`) is **not** offered to a vetoing `commit_hook`; neither
  is a rollback caused by closing a connection with an open
  transaction. Reached any other way (the raw `sqlite3_exec` binding,
  `prepare_v2`/`step` used directly) a hook finds no live relay and
  stays silent, exactly as if none were registered. A vetoing
  `commit_hook` does **not** protect a write made outside
  `exec`/`step`/`busy_exec`.
- **All three coexist**, on one connection or several, independently.
  Registering one does not disturb the other two.
- **The commit and rollback hook slots are the shim's.** On a
  connection with a `commit_hook`, a `rollback_hook` or a collation,
  the functions sqlite3 holds are the shim's own, which ask the APL
  hooks. `delete_commit_hook` and `delete_rollback_hook` remove the APL
  hook and leave the shim's in place. The raw `sqlite3_commit_hook` and
  `sqlite3_rollback_hook` are not bound.
- **A registered busy handler and all three hooks coexist.** A
  contended statement's retries go through the busy handler as usual.
  Once it succeeds, the update and commit hooks fire for that statement
  normally.
- **None of the three may use the connection its own statement is
  running on.** A different connection is fine, including SQL that
  calls user functions, provided it goes through
  `exec`/`step`/`busy_exec`.
- **A signal inside `update_hook` or `rollback_hook`** is reported to
  the caller with its own `⎕EN` and message, same as `commit_hook`'s.
  Both are fire-and-forget: the change they were reporting on has
  already happened and is not undone by the failure.
- `close` drops all three hooks.

## Progress handlers

`progress_handler` asks an APL function, every n virtual-machine
instructions, whether to carry on. Nonzero interrupts the statement, which
reaches the caller as `SQLITE_INTERRUPT`; 0 continues.

```apl
      db ← sqlite3.open ':memory:'
      Ticks ← 0
      Watch ← {Ticks +← 1 ⋄ Ticks > 50}      ⍝ give up after 50 checks
      sqlite3.progress_handler db 1000 'Watch'
```

The arguments are `(db n fn)`. `fn` is an APL expression on the same terms
as every other callback here, and it is called **monadically with the
connection handle**. sqlite3 gives a progress callback nothing else, not
even a count of its own invocations, so a handler that wants to know how
far along it is must count for itself.

`n` is the instruction interval. `n≤0` removes the handler, which is
sqlite3's own rule for this call. `delete_progress_handler db` also removes
it.

The same conditions apply as to the change hooks: it fires only for
statements run through this binding's `exec`, `step` or `busy_exec`, an
error inside it aborts the statement and reaches the caller with its own
`⎕EN`, and a handler answering something that is not a number is a caller
fault. Reached any other way it finds no live relay and answers "continue",
so a statement is never cancelled on behalf of a handler that could not be
called.

## Collations

`create_collation` registers an APL function as a collating sequence,
for `COLLATE name` in SQL: in `ORDER BY`, in comparisons, in a column
definition and in an index.

```apl
      db ← sqlite3.open ':memory:'
      NoCase ← {a b←⎕C¨⍵ ⋄ (⊃⍋a b)-⊃⍒a b}
      sqlite3.create_collation db 'apl_nocase' 'NoCase'
      sqlite3.exec db 'CREATE TABLE t (w TEXT COLLATE apl_nocase UNIQUE)'
```

- `create_collation (db name fn)`: `fn` is an APL expression on the same
  terms as every other callback here. It is called monadically with the
  two texts, each a character vector, and answers a negative number,
  zero or a positive one as the first sorts before, with or after the
  second. A collation of that name on the connection is replaced; names
  match without regard to ASCII case.
- `delete_collation (db name)` removes it. Both need the shim. While a
  statement is running on the connection sqlite3 refuses, with
  `SQLITE_BUSY`, to replace or delete a collation that exists.
- The built-in names are sqlite3's to rule on: deleting `NOCASE` or
  `RTRIM` removes it for the connection, and a collation registered as
  `BINARY` is never used.
- Text that is not valid UTF-8 arrives with one character per byte.
- The answers must be consistent with each other: sqlite3 requires it
  and nothing checks it. An index built under a collation is only valid
  under the same order, so register the collation before using a
  database that names it, and `REINDEX` after changing what it answers.
- It is asked under `exec`, `step` and `busy_exec`, and under
  `prepare_v2` when sqlite3 plans a statement against the statistics
  `ANALYZE` gathers.
- A fault inside it, or an answer that is not one number, reaches the
  caller with its own `⎕EN`. sqlite3 gives a comparison no way to fail,
  so that comparison is answered in byte order and sqlite3 is asked to
  interrupt. The interrupt is the connection's, not the statement's:
  - every statement running on the connection stops with
    `SQLITE_INTERRUPT`, and a write stopped inside an explicit
    transaction rolls the whole transaction back;
  - a statement that was all but finished can complete all the same.
    Inside an explicit transaction `exec` then goes on to the statements
    after it;
  - a write transaction open when a comparison could not be made is
    never committed. In autocommit the statement's own commit is
    refused, so nothing it wrote remains. In an explicit transaction
    the caller is told at the statement, and `COMMIT` is then refused
    with `SQLITE_CONSTRAINT` and rolls the transaction back, even after
    `ROLLBACK TO` a savepoint that undid the statement. A refused
    `RELEASE` of an outermost savepoint undoes what was written and
    leaves the savepoint open, as sqlite3 does for any commit hook that
    refuses. This is done
    through the connection's commit hook, which `commit_hook` shares; a
    commit or rollback hook set on the connection by other code
    displaces it;
  - a transaction that is rolled back, by any route, is forgotten: the
    next transaction on the connection is judged on its own. This is
    done through the connection's rollback hook, which `rollback_hook`
    shares in the same way;
  - a `blob_close` that would commit is refused like any other commit,
    so a comparison that fails while a blob is open for writing outside
    a transaction loses the blob write;
  - an APL aggregate in a statement stopped this way still has its
    final function called, with what it had accumulated;
  - after a fault under `step`, finalize or reset that statement
    first: until then sqlite3 refuses other work on the connection with
    `SQLITE_INTERRUPT`, and refuses to replace the collation.
- The same happens when it cannot be asked: under a raw `sqlite3_*`
  call, where nothing reports it but `SQLITE_INTERRUPT`, and after the
  library is initialised again with the shim, where the caller is told
  the registration is stale until it is made again. Initialised again
  without the shim, the caller gets `SQLITE_INTERRUPT`, or
  `SQLITE_CONSTRAINT` from a statement that finished and was refused its
  commit, and the collation can be neither replaced nor deleted.

## Virtual tables

`create_module` makes an APL matrix queryable as a table. The table is
read-only.

```apl
      db ← sqlite3.open ':memory:'
      Decl ← {'CREATE TABLE x(n INTEGER, square INTEGER)'}
      Rows ← {↑{⍵,⍵×⍵}¨1 2 3 4 5}
      sqlite3.create_module db 'squares' 'Decl' 'Rows'
      sh ← sqlite3.prepare_v2 db 'SELECT square FROM squares WHERE n > 3'
      sqlite3.table sh
16
25
      sqlite3.finalize sh
```

- `create_module (db name connect rows)`: `connect` and `rows` are APL
  expressions on the same terms as every other callback here, each
  called monadically. `delete_module (db name)` removes the module.
  Both need the shim. Names match without regard to ASCII case, and
  registering a name again replaces it. Both are refused on a
  connection while one of its modules is inside `connect`.
- The module is a table by its own name, and `CREATE VIRTUAL TABLE t
  USING name(args)` makes further tables from it.
- `connect args` answers the table's declaration, a `CREATE TABLE`
  statement that names the columns. `args` is what sqlite3 gives a
  module: its name, the database name, the table name, then each
  argument of `CREATE VIRTUAL TABLE` as written.
- `rows args` answers the whole table: a matrix with one row per row
  and one column per declared column, in the values `bind` takes
  (`⎕NULL`, numbers, character vectors, byte vectors). A column past
  the matrix reads as NULL. The rowid is the row's position, from 0.
- `rows` is told nothing of the statement. sqlite3 does all the
  filtering, so a `WHERE` clause never changes what `rows` must answer.
- `rows` is asked each time the table is scanned, so once for each row
  it is joined to, and the shim copies what it answers.
- `connect` is asked while a statement is compiled, under `exec`,
  `step`, `busy_exec` and `prepare_v2`, and `rows` while it runs,
  under the first three. A fault in
  either, or an answer of the wrong kind, fails the statement and
  reaches the caller with its own `⎕EN`.
- Under a raw `sqlite3_*` call neither can be asked, and the statement
  fails with `SQLITE_ERROR` and a message saying so.
- A table finds its module by connection and name each time it is
  scanned. After `delete_module`, or after the library is initialised
  again, a table already made from the module fails with a message
  saying the registration is stale, or with sqlite3's `no such
  module` once it has read the schema again, until that name is
  registered again on that connection. Registering the name again changes what
  tables already made from it answer.

## Authorizers

`set_authorizer` asks an APL function, while each statement on a
connection is compiled, whether the statement may do each thing it does.
It is sqlite3's way to run SQL that is not trusted.

```apl
      db ← sqlite3.open ':memory:'
      ReadOnly ← {(⊃⍵)∊sqlite3.(SQLITE_SELECT SQLITE_READ SQLITE_FUNCTION): sqlite3.SQLITE_OK ⋄ sqlite3.SQLITE_DENY}
      sqlite3.set_authorizer db 'ReadOnly'
      sqlite3.exec db 'CREATE TABLE t (a)'
Sqlite3 error: SQLITE_AUTH: not authorized
```

- `set_authorizer (db fn)`: `fn` is an APL expression on the same terms
  as every other callback here. It is called monadically with
  `(action a b c d)`: an action code, `SQLITE_CREATE_INDEX` to
  `SQLITE_RECURSIVE`, and the four strings sqlite3 gives for that
  action, `''` where it gives none.
- It answers `SQLITE_OK` to allow, `SQLITE_DENY` to fail the statement
  with `SQLITE_AUTH`, or `SQLITE_IGNORE` to read a column as NULL. Any
  other answer is a caller fault, `⎕EN` 8, and the statement is not
  compiled.
- `SQLITE_IGNORE` is not a refusal. What it does to an action other
  than a read is sqlite3's rule: an ignored INSERT inserts nothing, an
  ignored DELETE still deletes. Refuse with `SQLITE_DENY`.
- One authorizer per connection: a second replaces the first.
  `delete_authorizer db` removes it. Both need the shim.
- It is asked under `prepare_v2`, `exec` and `busy_exec`, and under
  `step` when sqlite3 compiles the statement again, as it does after a
  schema change and after any `set_authorizer` or `delete_authorizer`.
  A statement already returning rows is not compiled again until it is
  reset: a new authorizer does not reach the rest of its rows.
- `blob_open` and `table_column_metadata` do not ask it.
- A fault inside it reaches the caller with its own `⎕EN` and the
  statement is not compiled.
- Whenever it cannot be asked, the answer is `SQLITE_DENY`: under a raw
  `sqlite3_*` call, and after the library is initialised again, until
  the authorizer is deleted or set again, which takes an `init` with
  the shim. This is the opposite of the hooks and the progress handler,
  which then let the statement through.
- Given two statements, `prepare_v2` compiles the second in order to
  refuse it, so the authorizer is asked about it too, and its denial or
  fault is what the caller gets.
- It must not change the connection it is asked about; that is
  sqlite3's rule.

## Trace callbacks

`trace_v2` registers an APL function to be told about statement, profile and
row events on a connection. The mask is an OR of the `SQLITE_TRACE_*`
constants:

```apl
      db ← sqlite3.open ':memory:'
      Log ← ⍬
      Note ← {Log ,← ⊂⍵ ⋄ 0}
      sqlite3.trace_v2 db (sqlite3.SQLITE_TRACE_STMT+sqlite3.SQLITE_TRACE_PROFILE) 'Note'
```

The arguments are `(db mask fn)`, and `fn` is called **monadically with
`(event sql nanoseconds)`**:

| Event | `sql` | `nanoseconds` |
|---|---|---|
| `SQLITE_TRACE_STMT` | the unexpanded SQL, or an SQL comment beginning `--` for a trigger subprogram | 0 |
| `SQLITE_TRACE_PROFILE` | the statement's SQL | how long it took |
| `SQLITE_TRACE_ROW` | the statement's SQL | 0 |

A trigger therefore reports more than one statement event: one for the
outer statement, and one comment event per subprogram.

The profile time is sqlite3's own approximation. A very fast statement can
report 0, so do not treat a zero as an error.

Fire-and-forget: sqlite3 ignores what the callback returns, so nothing it
answers can steer anything. It must still return a value, as every callback
here must.

`mask 0` removes the callback, and so does `delete_trace_v2 db`.

`SQLITE_TRACE_CLOSE` is accepted in the mask but never arrives. It fires
inside `sqlite3_close`, which is a raw binding with no relay live, so the
event is dropped rather than delivered.

## Interrupting a statement

`interrupt db` asks the connection to stop what it is running. A running
statement that has more work to do signals `SQLITE_INTERRUPT` at its next
`step`.

```apl
      sh ← sqlite3.prepare_v2 db 'SELECT i FROM t'
      rc ← sqlite3.step sh
      sqlite3.interrupt db
      rc ← sqlite3.step sh
Sqlite3 error: SQLITE_INTERRUPT: interrupted
```

It can be called between two steps, as above, or from inside a callback
(a user function, a progress handler, an update hook) while `exec`, `step`
or `busy_exec` runs the statement. It needs no shim; the callbacks do.

- A statement that finishes before it next checks for an interrupt
  completes normally, with no error. A single-row INSERT that interrupts
  itself from a user function inserts its row.
- With nothing running it is a no-op, and the next statement runs normally.
- It applies to the connection: every running statement on it is
  interrupted, and other connections are untouched.
- While a statement is left partway through its rows the interrupt stays in
  force, and `prepare_v2` and `exec` on that connection signal
  `SQLITE_INTERRUPT` too. `step`, `reset` or `finalize` the statement to
  clear it.
- An interrupted statement can be run again without a `reset`.
- An interrupted INSERT, UPDATE or DELETE inside an explicit transaction
  rolls back the whole transaction.
- The result is a shy `⍬`. In a dfn write `_←sqlite3.interrupt db`: called
  bare, a shy function ends the dfn.
- A NULL handle signals `SQLITE_MISUSE`.

## Column metadata

`table_column_metadata` reports what the schema says about one column.

```apl
      sqlite3.exec db 'CREATE TABLE t (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL COLLATE NOCASE, x)'
      sqlite3.table_column_metadata db 'main' 't' 'id'
 INTEGER  BINARY  0 1 1
      sqlite3.table_column_metadata db 'main' 't' 'name'
 TEXT  NOCASE  1 0 0
```

The argument is `(db dbname table column)`. The result is
`(decltype collation notnull primarykey autoincrement)`: two character
vectors and three flags, each 0 or 1.

- `dbname` is `'main'`, `'temp'` or the name of an attached database. An
  empty `dbname` searches every database; a temp table then answers ahead
  of a `main` table of the same name.
- The declared type is the text of the declaration, and empty for a column
  declared without one.
- `rowid` answers for any table that has one, including a table with no
  integer primary key.
- A missing column, table or database, a view, and `rowid` of a
  `WITHOUT ROWID` table signal `SQLITE_ERROR: no such table column`.
- A name that is not text, or that contains a NUL, is a caller fault
  (`⎕EN` 8), and so is an argument that is not four elements.
- A NULL handle signals `SQLITE_MISUSE`.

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

`bind` stores an integer held in a 64-bit float exactly, up to the
int64 range, and so does the result of a user function. `bind_int64`
cannot for a float beyond 2*53: in `bind_int64 sh 1 x` the statement
handle is a 128-bit decimal, so APL converts `x` to one before the call
and drops low digits. The same happens to `bind` when its value vector
is all numbers and one of them is a 128-bit decimal, a handle or a large
rowid included. Give such a value as a 128-bit decimal (`⎕FR←1287`)
itself.

## Incremental BLOB I/O

`column_blob` and `bind_blob` move a whole value. These read and write
part of one in place:

```apl
      db←sqlite3.open ':memory:'
      sqlite3.exec db 'CREATE TABLE media (id INTEGER PRIMARY KEY, data BLOB)'
      sh←sqlite3.prepare_v2 db 'INSERT INTO media VALUES (1, ?)'
      sqlite3.bind_zeroblob sh 1 8
      sqlite3.step sh
101
      sqlite3.finalize sh
      blob←sqlite3.blob_open db 'main' 'media' 'data' 1 1
      sqlite3.blob_bytes blob
8
      sqlite3.blob_write blob (1 2 3 4) 0
      sqlite3.blob_write blob (5 6 7 8) 4
      sqlite3.blob_read blob 3 2
3 4 5
      sqlite3.blob_close blob
      sqlite3.close db
```

- `bind_zeroblob (stmt index n)` binds a BLOB of `n` zero bytes. A write
  cannot change a value's size, so this is how a value of the right size
  gets there first. A size above the connection's length limit binds, and
  the statement then fails at `step` with `SQLITE_TOOBIG`.
- `blob_open (db dbname table column rowid flags)` returns a handle on
  one value. `flags` 0 opens it for reading, any other integer for
  reading and writing. `dbname` is `'main'`, `'temp'` or an attached
  name. The value must be a BLOB or TEXT; TEXT is seen as its UTF-8
  bytes. A view, a `WITHOUT ROWID` table, and for writing an indexed
  column, are refused.
- `blob_bytes blob` is the size of the value.
- `blob_read (blob count offset)` returns `count` bytes as a vector.
- `blob_write (blob bytes offset)` overwrites in place. `bytes` is a
  numeric vector of integers 0…255.
- `blob_reopen (blob rowid)` moves the handle to another row of the same
  column.
- `blob_close blob` releases the handle.

A read or write that reaches outside the value signals `SQLITE_ERROR`
and transfers nothing. A write on a handle opened for reading signals
`SQLITE_READONLY`. A count, offset, size, rowid or flag that is not an
integer in range is `⎕EN` 8.

Outside a transaction, closing the last handle open for writing commits
what the connection has pending: the handles' writes and any change made
since by other means. If sqlite3 fails that close and the write
transaction ends with it, `blob_close` signals: whatever was pending is
lost. Otherwise a code the handle has already signalled is not signalled
again: `blob_close` returns it. The handle is released in every case.

While a handle is open, `close` of its connection signals `SQLITE_BUSY`,
and so does `COMMIT` if the handle was opened for writing.

A handle dies when its row is changed or deleted by other means, when a
`blob_reopen` fails, or when a transaction is rolled back, if the
handle was opened for writing or the rollback undoes a schema change.
It learns of this at its next `blob_read` or `blob_write`, which signals
`SQLITE_ABORT`; `blob_bytes` answers 0 or the old size. A `blob_reopen`
revives a handle whose row changed and has not been read since; on any
other dead handle it signals `SQLITE_ABORT` too.

`close` of the connection releases a handle that has failed a reopen,
or that has signalled `SQLITE_ABORT` because its row changed. Every
other handle keeps the connection open until `blob_close`, including
one that died and has not been used since, and one killed by a rollback.

Close a handle opened for writing before anything else changes its
row. If the row changes while a write is pending, the write and the
other change are committed together when the handle is next used or
closed. Should that commit fail, both are lost. `blob_close` signals
the failure; a `blob_read`, `blob_write` or `blob_reopen` made first
signals only `SQLITE_ABORT`, and the close after it returns
`SQLITE_OK`.

After a `ROLLBACK`, close every handle that was open for writing before
doing anything else. While such a handle stays open, changes made
outside a transaction are not committed. Closing it commits them only
if it has not been used since the `ROLLBACK`. Otherwise they are rolled
back, by a `blob_reopen`, or by `blob_close` after a `blob_read` or
`blob_write`, and the call that rolls them back signals `SQLITE_ABORT`.

A `blob_reopen` on a handle that has failed a reopen, or that has
signalled `SQLITE_ABORT` because its row changed, signals `SQLITE_ABORT`
with no message: sqlite3 records none for it.

The library knows which handles are open. `blob_bytes`, `blob_read`,
`blob_write` and `blob_reopen` signal `SQLITE_MISUSE` for anything else,
a handle already closed included. `blob_close` of such a value calls
nothing and returns `SQLITE_MISUSE`; of 0, `SQLITE_OK`. A handle is one
number, so a vector of handles is such a value too. A closed handle is
recognised until sqlite3 gives its address to a new one.

A rowid beyond 2*53 must be a 128-bit decimal (`⎕FR←1287`), which is how
`last_insert_rowid` returns one. An F8 of that size reaches sqlite3
rounded, as a different rowid. `blob_open` refuses it.
`blob_reopen` cannot: a handle is itself a 128-bit decimal, so
`blob (2*62)` is converted, and rounded, before the call.

## Online backup

Copies one database into another while the source stays in use:

```apl
      src←sqlite3.open ':memory:'
      sqlite3.exec src 'CREATE TABLE t (a)'
      sqlite3.exec src 'INSERT INTO t VALUES (1), (2), (3)'
      dst←sqlite3.open ':memory:'
      b←sqlite3.backup_init dst 'main' src 'main'
      sqlite3.backup_step b ¯1
101
      sqlite3.backup_finish b
      sh←sqlite3.prepare_v2 dst 'SELECT count(*) FROM t'
      sqlite3.table sh
3
      sqlite3.finalize sh
      sqlite3.close src
      sqlite3.close dst
```

- `backup_init (dest destname source sourcename)` returns a handle. The
  names are database names within each connection, `'main'` for the
  database it was opened on. The two connections must differ.
- `backup_step (backup npages)` copies up to `npages` pages, and all
  that remain when `npages` is negative. It returns `SQLITE_OK` when
  there is more to copy and `SQLITE_DONE` when there is not.
  `SQLITE_BUSY` and `SQLITE_LOCKED` are returned too: the step can be
  tried again. Any other code is final and is signalled, by its symbol
  alone: sqlite3 records no message for it.
- `backup_remaining backup` and `backup_pagecount backup` answer the
  pages still to copy and the pages in the source, as of the last
  `backup_step`. Both are 0 before the first.
- `backup_finish backup` releases the handle. A copy that has not
  reached `SQLITE_DONE` is abandoned and the destination is as it was.
  The shy result is `SQLITE_OK`, or the error code the backup last
  recorded, normally that of the last `backup_step`. It does not
  signal.

A change to the source made through the source connection is picked up:
the copy starts over. While the source connection holds a write
transaction open, `backup_step` returns `SQLITE_BUSY`.

Until `backup_finish`, `close` of either connection signals
`SQLITE_BUSY`. Do not use the destination connection for anything else
until then. This is sqlite3's rule and the library does not enforce it:
a read through the destination can signal `SQLITE_CORRUPT`, and a write
through it ends the interpreter with `syserror 999`.

The library knows which backup handles are open. Any other value, a
handle already finished included, is refused as `SQLITE_MISUSE`;
`backup_finish` of such a value returns `SQLITE_MISUSE`.

## Runtime counters

sqlite3 keeps counters for the process, for each connection and for each
prepared statement:

```apl
      db←sqlite3.open ':memory:'
      sqlite3.exec db 'CREATE TABLE t (a)'
      sqlite3.exec db 'INSERT INTO t VALUES (3), (1), (2)'
      sh←sqlite3.prepare_v2 db 'SELECT a FROM t ORDER BY a'
      {}sqlite3.table sh
      sqlite3.stmt_status sh sqlite3.SQLITE_STMTSTATUS_SORT 0
1
      sqlite3.stmt_status sh sqlite3.SQLITE_STMTSTATUS_FULLSCAN_STEP 0
2
      0<⊃sqlite3.db_status db sqlite3.SQLITE_DBSTATUS_STMT_USED 0
1
      0<⊃sqlite3.status sqlite3.SQLITE_STATUS_MEMORY_USED 0
1
      sqlite3.finalize sh
      sqlite3.close db
```

- `status (op reset)` returns `(current highwater)` for a process-wide
  `SQLITE_STATUS_*` counter.
- `db_status (db op reset)` returns `(current highwater)` for one of a
  connection's `SQLITE_DBSTATUS_*` counters.
- `stmt_status (stmt op reset)` returns one of a statement's
  `SQLITE_STMTSTATUS_*` counters, a single number.

`reset` is 0 or 1. With 1 the call answers what it found and then
resets: a highwater mark to the current value, a count to zero.
`SQLITE_STMTSTATUS_MEMUSED` is not reset. A library built or configured
with memory statistics off, as the macOS system one is, answers 0 for
the memory counters of `status`.

`status` and `db_status` signal a counter sqlite3 does not know by the
code alone, `SQLITE_MISUSE` and `SQLITE_ERROR` respectively.
`stmt_status` refuses one itself, with `⎕EN` 8, as sqlite3 does not
check it. A NULL connection or statement signals `SQLITE_MISUSE`.

## Loading extensions

A compiled sqlite3 extension is loaded into one connection, after that
connection has been told to allow it:

```apl
      sqlite3.enable_load_extension db 1
      sqlite3.load_extension db '/path/to/extension.dylib' ''
      sqlite3.enable_load_extension db 0
```

- `enable_load_extension (db onoff)` turns loading on (1) or off (0)
  for this connection. It is off when a connection is opened, also on
  a library built to open connections with it on: `open` and `open_v2`
  turn it off.
- `load_extension (db file entry)` loads `file`. `entry` names the
  extension's entry point; `''` leaves sqlite3 to find it, as
  `sqlite3_extension_init` or from the file's name. A failure signals
  with sqlite3's reason, `not authorized` while loading is off.

An extension is native code run inside the interpreter's process, which
is why loading is off until asked for. Enabling it does not let SQL load
one: the SQL function `load_extension()` stays refused.

`enable_load_extension` needs the shim. Without it both functions are
there and loading cannot be turned on.

A library built without extension loading, as the macOS system one is,
has neither function: both signal `⎕EN` 11 saying so, and `init` works
on it as before.

## Connection settings

`db_config` changes one of a connection's `SQLITE_DBCONFIG_*` settings
and answers what the setting is afterwards. It needs the shim.

```apl
      sqlite3.db_config db sqlite3.SQLITE_DBCONFIG_ENABLE_FKEY 1
1
      sqlite3.db_config db sqlite3.SQLITE_DBCONFIG_ENABLE_FKEY ¯1
1
```

- `db_config (db op val)`: a `val` of 1 turns the setting on, 0 turns it
  off, and ¯1 reads it without changing it.
- `SQLITE_DBCONFIG_FP_DIGITS` holds a number: 4 to 23 sets it, any other
  `val` reads it.
- The settings offered are `SQLITE_DBCONFIG_ENABLE_FKEY` (1002) to
  `SQLITE_DBCONFIG_FP_DIGITS` (1023). `SQLITE_DBCONFIG_MAINDBNAME` and
  `SQLITE_DBCONFIG_LOOKASIDE` take other arguments and are refused, as
  is any other number, with `⎕EN` 8.
- A setting the sqlite3 library in use does not know signals
  `SQLITE_ERROR`.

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
`clear_bindings`, `busy_timeout`, `extended_result_codes`,
`busy_handler`, `delete_busy_handler`, `create_function`,
`create_aggregate`, `delete_function`, `blob_write`, `blob_reopen`,
`blob_close`, `backup_finish`, `enable_load_extension`,
`load_extension`, `create_collation`, `delete_collation`,
`create_module` and `delete_module`.

Shy does not mean unchecked. The `bind_*` family, `busy_timeout`,
`extended_result_codes`, `busy_handler`, `delete_busy_handler`,
`blob_write`, `blob_reopen`, `enable_load_extension`,
`load_extension`, `create_collation`, `delete_collation`,
`create_module`, `delete_module` and the
function registration calls route a
non-`SQLITE_OK` code through
sqlite3's own error message and SIGNAL it, so their shy result is a
confirmation rather than the error report. `finalize`, `reset` and
`clear_bindings` really do hand theirs back unchecked, because their rc
only repeats an error already reported about a resource sqlite3 has
freed regardless. `blob_close` does both: it signals a new failure and
returns a repeated one, or `SQLITE_MISUSE` for a handle it does not
hold. `backup_finish` only returns: its code repeats the last
`backup_step`. `bind` signals too, but for caller faults of its own
(`⎕EN` 8: wrong value count, an unsupported type) rather than for a
result code.

`backup_step` returns its four codes, displayed, and signals any other
by its symbol alone.

`step` returns `SQLITE_ROW`/`SQLITE_DONE` (displayed; assign it as the
examples do) and signals any error rc, a first-hand fault nothing else
reports, with sqlite3's own explanation in the message. A REAL column
holding `±Inf` cannot become an APL number; the error names it, and
`CAST(x AS TEXT)` reads it.

An error message names the `SQLITE_*` symbol for the result code. When
extended result codes are enabled the symbol is the primary code's, with
the extended number after it, as in
`SQLITE_CONSTRAINT (2067): UNIQUE constraint failed: t.i`.

A third arm: `update_hook`, `delete_update_hook`, `commit_hook`,
`delete_commit_hook`, `rollback_hook`, `delete_rollback_hook`,
`set_authorizer` and `delete_authorizer` return
**nothing at all**, not shyly withheld: there is simply no result.
`exec` and `close` are the same. Nothing to assign, nothing a bare call
would display.

`interrupt` has no status either, and returns a shy `⍬`.

## NOTE: THIS IS C!

This tracks the underlying API closely. The values returned by, for example, `prepare_v2` are essentially C pointers. No attempts have been made to protect the APL user from the sharp edges this entails: you need to free up resources you're done with (with `finalize` and `close`). If you free a resource that's already been freed, Bad Things may happen.

A handle of 0 is the one bad handle that is safe, on any build of
sqlite3. A connection of 0 signals `SQLITE_MISUSE`, except that `close`
ignores it and a call refused for another reason first (no shim, a bad
argument) says that. A statement of 0 reads as one with no columns and
no parameters: `column_text`, `column_blob`, `column_name` and
`column_decltype` answer empty, `column_type` answers `SQLITE_NULL`, the
other `column_*` calls and the counts answer 0, and `reset` and
`finalize` return `SQLITE_OK`. `step`, `table` and `stmt_status` signal
`SQLITE_MISUSE`, and `clear_bindings` returns it.

One sharp edge is not sqlite3's but Dyalog's. Without the shim, do not
hold an open handle across a `⎕FIX` of `sqlite.apln`. A `⎕FIX` empties the namespace
before re-running the script, so every `⎕NA` name is momentarily gone,
which releases libsqlite3 and unmaps it. Any handle you were holding is
then a pointer into unmapped memory, and using it is `syserror 999`: no
error you can trap, and the interpreter is gone. Close your handles first,
or re-open them afterwards.

Calling `init` again is safe, and so is calling it with a different
library. It is the `⎕FIX` that does the damage, not the re-declaration.
If you need a handle to survive one, declare any `⎕NA` name against the
same library in a namespace you are not `⎕FIX`ing; that keeps the image
mapped:

```apl
      'pin'⎕NA'P ',lib,'|sqlite3_libversion'
```

With the shim, `init` pins the shim and with it libsqlite3 for the life of
the process, so a handle stays usable across a `⎕FIX`. Everything
registered through it before the `⎕FIX` is gone all the same: an SQL
function registered earlier aborts its statement as stale, and an earlier
hook is not called. A second `init` has the same effect.

A `⎕FIX` also forgets every blob and backup handle, with or without the
shim: each is refused as `SQLITE_MISUSE` afterwards and can no longer be
closed or finished. The connection of a forgotten blob handle and the
source of a forgotten backup will not close; the destination of one
will, and is no longer protected. Close blob
handles and finish backups before a `⎕FIX`. A rebuilt shim at the same path is not
loaded until the process restarts.