/* C shim for the Dyalog sqlite3 bindings.
 *
 * ⎕NA's callback type ∇ hands C a trampoline that is live only for the
 * duration of the ⎕NA call that received it, and that discards the APL
 * function's result. sqlite3 stores the function pointers it is given and
 * calls them later, so it can never be handed one directly. This shim owns
 * the stable pointers sqlite3 stores and relays each invocation to whichever
 * trampoline is live.
 *
 * Two shapes, because callbacks differ in when they can fire. ONE of them —
 * busy_exec's operand — only ever fires while a statement on its own
 * connection is running, so sqlite3apl_busy_exec keeps registration, statement
 * and unregistration inside one ⎕NA call. Everything else here fires during
 * arbitrarily many later, unrelated statements — a user-defined SQL function,
 * a registered busy handler, a change or transaction hook — and cannot be
 * scoped that way: those dispatchers are registered once and read udf_cb,
 * which every SQL-executing entry point here sets from its own ∇ argument for
 * the duration of its call.
 *
 * Two allocations, both freed by sqlite3: a collation's context (see
 * sqlite3apl_create_collation) and a connection's record (see conn_get).
 * Nothing else is allocated: the busy relay
 * context is a stack local, an update hook's payload pack is another, and
 * udf_cb is a saved-and-restored static. Every
 * handler sqlite3 is given here points at a fixed function in this file, never
 * into a frame — busy_relay's is unregistered before sqlite3apl_busy_exec
 * returns because its context is a dead stack frame after that, while the
 * dispatchers the APL side registers (busy_dispatch, update_dispatch, and
 * commit_guard and rollback_guard in front of commit_dispatch and
 * rollback_dispatch) are deliberately LEFT registered, which is safe because
 * none of them points into a frame: each reads udf_cb, the two guards also
 * read the connection's record, which lives as long as the connection, and
 * the one payload that does live in a frame is read by APL while that frame
 * is still alive.
 */

#include <dlfcn.h>
#include <sqlite3.h>
#include <stdint.h>
#include <string.h>

typedef void (*apl_busy_cb)(uintptr_t, uintptr_t);
typedef void (*apl_udf_cb)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);

/* Which callback sqlite3 asked for. One relay serves every kind, so the kind
 * travels with the call. The alternative, a relay pointer per kind saved and
 * restored at every site, is one chance per kind to forget one, and the
 * NULL-relay refusal and the clear-and-restore would then have to be written
 * once per kind and stay written. The count has grown
 * repeatedly; the shape is what keeps that cheap.
 *
 * The relay's four pointer-width arguments are what caps a kind's payload:
 * the kind takes one, so three are left. An update hook's five values do not
 * fit, and neither do a trace callback's P and X nor an authorizer's action
 * and four strings, so those travel through memory instead. */
#define UDF_SCALAR 0
#define UDF_STEP 1
#define UDF_FINAL 2
#define UDF_BUSY 3
#define UDF_UPDATE 4
#define UDF_COMMIT 5
#define UDF_ROLLBACK 6
#define UDF_PROGRESS 7
#define UDF_TRACE 8
#define UDF_AUTH 9
#define UDF_COLLATE 10

/* The APL relay for user-defined functions. Non-NULL only while an entry
 * point below that was given one is on the stack, and NULL whenever APL is
 * running: the entry points set it around their sqlite3 call, and both
 * callbacks below clear it around theirs. Each half is saved and restored
 * rather than assigned, so no half has to know what the other did. Today
 * that makes the entry points' `saved` always NULL — the callbacks got
 * there first — but the invariant is what matters, not which assignment
 * currently establishes it. A stale trampoline is a syserror, so NULL here
 * has to mean "refuse", not "call anyway". */
static apl_udf_cb udf_cb;
/* Plain static, not _Thread_local. The save-and-restore discipline is
 * per-CALL, so two APL threads each inside an entry point here would clobber
 * one another's relay. It is safe because Dyalog serialises ⎕NA calls, not
 * because this file makes it so — the busy relay's context, a stack local,
 * is thread-safe by construction and this is not. */

static void udf_invoke(sqlite3_context *ctx, int argc, sqlite3_value **argv,
                       uintptr_t kind) {
    apl_udf_cb cb = udf_cb;

    if (!cb) {
        sqlite3_result_error(ctx, "no live APL relay: an APL user function can "
                                  "only run under this binding's exec, step "
                                  "or busy_exec",
                             -1);
        return;
    }
    /* Cleared for the duration of the APL callback, and restored after. The
     * trampoline resolves against whichever ⎕NA call is INNERMOST, so if the
     * APL side runs SQL through a ⎕NA function that carries no ∇ of its own —
     * the raw sqlite3_exec binding, say — invoking this one is a syserror
     * rather than an error. With the relay cleared, that nested invocation
     * takes the refusal above instead. An entry point below sets it again,
     * which is what makes SQL run from inside a user function work. */
    udf_cb = 0;
    cb((uintptr_t)(void *)ctx, (uintptr_t)argc, (uintptr_t)(void *)argv, kind);
    udf_cb = cb;
}

static void udf_dispatch(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
    udf_invoke(ctx, argc, argv, UDF_SCALAR);
}

static void udf_step(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
    udf_invoke(ctx, argc, argv, UDF_STEP);
}

/* The release relay. Non-NULL only while sqlite3apl_reset or
 * sqlite3apl_finalize is on the stack. Those two can run an xFinal, for an
 * aggregate still in flight on the statement, and nothing else of the
 * caller's: a trigger program stopped by RAISE(IGNORE) leaves its aggregate
 * unfinished, and RETURNING then hands back a row with it pending. The APL
 * side must hear of that xFinal to release the accumulator, and must hear of
 * nothing more, so this is a second pointer and not udf_cb: with udf_cb set,
 * a commit completed by the reset would be offered to a commit hook, and
 * the hook dispatchers would run under two calls that are documented not to
 * run them. Only udf_final reads it. */
static apl_udf_cb final_cb;

/* xFinal takes no arguments: an aggregate's values were all delivered to
 * xStep. sqlite3 calls it exactly once per aggregate instance, INCLUDING for
 * an instance whose statement was abandoned before the aggregate produced a
 * value, which is what makes it the one place an APL-side accumulator can be
 * released. Under exec, step and busy_exec that goes through the ordinary
 * relay; under reset and finalize, through the release relay, cleared around
 * the call for the reason udf_invoke clears its own. */
static void udf_final(sqlite3_context *ctx) {
    apl_udf_cb cb = final_cb;

    if (!udf_cb && cb) {
        final_cb = 0;
        cb((uintptr_t)(void *)ctx, 0, 0, UDF_FINAL);
        final_cb = cb;
        return;
    }
    udf_invoke(ctx, 0, 0, UDF_FINAL);
}

/* Addresses of the three fixed dispatchers sqlite3_create_function stores.
 * The APL side passes them straight back as that call's xFunc, xStep and
 * xFinal, which are the arguments ⎕NA cannot construct for itself. */
uintptr_t sqlite3apl_udf_addr(void) {
    return (uintptr_t)udf_dispatch;
}

uintptr_t sqlite3apl_xstep_addr(void) {
    return (uintptr_t)udf_step;
}

uintptr_t sqlite3apl_xfinal_addr(void) {
    return (uintptr_t)udf_final;
}

/* The one fixed busy handler sqlite3_busy_handler stores. Unlike the busy
 * relay below it is registered once and left registered, so it cannot carry a
 * trampoline of its own: it reads whichever relay is live, exactly as the
 * user-function dispatchers do.
 *
 * With no live relay it answers 0 — give up — and sqlite3 reports SQLITE_BUSY
 * as if no handler were registered. There is no sqlite3_context to report an
 * error through, so that is the whole of the refusal. */
static int busy_dispatch(void *p, int retries) {
    apl_udf_cb cb = udf_cb;
    /* Same width contract as the busy relay's: the APL side writes this
     * through its address with a 4-byte memcpy. Initialised to "give up", so
     * a relay that traps an error and writes nothing gives up. */
    volatile int decision = 0;
    _Static_assert(sizeof(decision) == 4, "APL pokes this 4 bytes wide");

    if (!cb) {
        return 0;
    }
    udf_cb = 0;
    cb((uintptr_t)p, (uintptr_t)retries, (uintptr_t)(void *)&decision, UDF_BUSY);
    udf_cb = cb;
    return decision;
}

uintptr_t sqlite3apl_busy_addr(void) {
    return (uintptr_t)busy_dispatch;
}

/* The three change-notification hooks. Registered once and left registered,
 * like busy_dispatch and for the same reason, so none of them carries a
 * context: each reads whichever relay is live.
 *
 * The relay takes four pointer-width arguments and the kind occupies one of
 * them, so an update hook's five pieces of data do not fit. The two strings
 * and the rowid travel through memory instead, in a stack array the APL side
 * reads while this frame is alive, the same route the busy handler's answer
 * already takes.
 *
 * uintptr_t, not sqlite3_int64: converting a pointer to a SIGNED integer is
 * implementation-defined (C11 6.3.2.3p6) while conversion to uintptr_t is
 * defined, and two of the three slots are pointers. The rowid, which really
 * is signed, stores as a well-defined modular conversion and gets its sign
 * back on the APL side, where peek_i64 reads slot 0 as I8 rather than as a
 * pointer. The C type carries no sign here; that is peek_i64's job. */
static void update_dispatch(void *p, int op, char const *zDb, char const *zTbl,
                            sqlite3_int64 rowid) {
    apl_udf_cb cb = udf_cb;
    uintptr_t pack[3];

    if (!cb) {
        return;
    }
    pack[0] = (uintptr_t)rowid;
    pack[1] = (uintptr_t)zDb;
    pack[2] = (uintptr_t)zTbl;
    udf_cb = 0;
    cb((uintptr_t)p, (uintptr_t)op, (uintptr_t)(void *)pack, UDF_UPDATE);
    udf_cb = cb;
}

/* Unlike every other hook here this one's answer steers sqlite3: non-zero
 * converts the COMMIT into a ROLLBACK. */
static int commit_dispatch(void *p) {
    apl_udf_cb cb = udf_cb;
    /* Initialised to VETO, the opposite of busy_dispatch's "give up", and for
     * the same underlying rule: the value that stands when the APL relay traps
     * an error and writes nothing must be the safe one. Here that is refusing
     * the commit — a transaction that lands while the caller is being told its
     * hook failed is a silent wrong answer, and the caller can always retry a
     * commit that did not happen. */
    volatile int decision = 1;
    _Static_assert(sizeof(decision) == 4, "APL pokes this 4 bytes wide");

    if (!cb) {
        /* No live relay: allow. The refusal has to read as "no hook
         * registered", exactly as busy_dispatch's does; vetoing would turn an
         * unreachable hook into silent data loss. Returned before decision is
         * read, so its initialiser governs the APL-error path alone. */
        return 0;
    }
    udf_cb = 0;
    cb((uintptr_t)p, (uintptr_t)(void *)&decision, 0, UDF_COMMIT);
    udf_cb = cb;
    return decision;
}

static void rollback_dispatch(void *p) {
    apl_udf_cb cb = udf_cb;

    if (!cb) {
        return;
    }
    udf_cb = 0;
    cb((uintptr_t)p, 0, 0, UDF_ROLLBACK);
    udf_cb = cb;
}

/* Three accessors rather than one taking the kind: the kind-to-dispatcher
 * choice is then APL, where a wrong pairing is a test away rather than a
 * rebuild away (coderules 13). */
/* sqlite3_progress_handler's callback. Its answer STEERS sqlite3: non-zero
 * interrupts the operation, which surfaces to the caller as SQLITE_INTERRUPT.
 * So it is shaped like commit_dispatch rather than the fire-and-forget hooks,
 * and for the same reasons. */
static int progress_dispatch(void *p) {
    apl_udf_cb cb = udf_cb;
    /* Initialised to INTERRUPT, the stop-safe value for the APL-error path,
     * exactly as commit_dispatch initialises to veto. If the APL handler
     * faults, the statement is going to fail anyway once cb_err reaches the
     * entry point, so stopping promptly beats running the query to completion
     * and only then reporting the fault. */
    volatile int decision = 1;
    _Static_assert(sizeof(decision) == 4, "APL pokes this 4 bytes wide");

    if (!cb) {
        /* No live relay: CONTINUE. The refusal must read as "no handler
         * registered", the way commit_dispatch's allows; interrupting here
         * would turn an unreachable handler into a spuriously cancelled
         * query. Returned before decision is read, so its initialiser governs
         * the APL-error path alone. */
        return 0;
    }
    udf_cb = 0;
    cb((uintptr_t)p, (uintptr_t)(void *)&decision, 0, UDF_PROGRESS);
    udf_cb = cb;
    return decision;
}

/* sqlite3_trace_v2's callback. Fire-and-forget: sqlite3 documents the return
 * value as currently ignored and asks for zero, so this always answers zero
 * and there is no decision slot to relay.
 *
 * Its P and X travel through memory, as an update hook's strings do. The relay
 * has four pointer slots, one carrying the kind and one the pArg, so the two
 * remaining values cannot both ride in registers. What P and X MEAN depends on
 * the event, and the APL side decodes that; this function only forwards them.
 */
static int trace_dispatch(unsigned t, void *c, void *p, void *x) {
    apl_udf_cb cb = udf_cb;
    uintptr_t pack[2];

    if (!cb) {
        return 0;
    }
    pack[0] = (uintptr_t)p;
    pack[1] = (uintptr_t)x;
    udf_cb = 0;
    cb((uintptr_t)c, (uintptr_t)t, (uintptr_t)(void *)pack, UDF_TRACE);
    udf_cb = cb;
    return 0;
}

/* sqlite3_set_authorizer's callback. Its answer is the whole point: an
 * authorizer exists to refuse, so every path on which the APL function cannot
 * be asked, or does not answer, DENIES. That is the opposite of
 * commit_dispatch's and progress_dispatch's no-relay answer, and deliberately:
 * allowing on behalf of an authorizer that cannot be reached would let through
 * exactly the SQL it was registered to stop.
 *
 * The action and the four strings travel through memory, as an update hook's
 * payload does.
 *
 * It is asked while a statement is compiled, and sqlite3apl_prepare_v2 must
 * let it be asked without making compiling a place where a busy handler or a
 * progress handler runs, which with udf_cb set it would be. So that entry
 * point supplies prep_cb, read only by the two dispatchers sqlite3 calls for
 * while it compiles and whose answer it cannot do without: this one and
 * coll_dispatch. Under exec, step and busy_exec the ordinary relay
 * serves. Both are cleared around the APL call: with either left set, SQL the
 * authorizer itself compiles through a raw binding would be relayed through a
 * trampoline that is not the innermost one. */
static apl_udf_cb prep_cb;

static int auth_dispatch(void *p, int action, const char *a, const char *b,
                         const char *c, const char *d) {
    apl_udf_cb cb = udf_cb;
    apl_udf_cb acb = prep_cb;
    uintptr_t pack[5];
    volatile int decision = SQLITE_DENY;
    _Static_assert(sizeof(decision) == 4, "APL pokes this 4 bytes wide");

    if (!cb && !acb) {
        return SQLITE_DENY;
    }
    pack[0] = (uintptr_t)action;
    pack[1] = (uintptr_t)a;
    pack[2] = (uintptr_t)b;
    pack[3] = (uintptr_t)c;
    pack[4] = (uintptr_t)d;
    udf_cb = 0;
    prep_cb = 0;
    (cb ? cb : acb)((uintptr_t)p, (uintptr_t)(void *)&decision,
                    (uintptr_t)(void *)pack, UDF_AUTH);
    udf_cb = cb;
    prep_cb = acb;
    return decision;
}

uintptr_t sqlite3apl_auth_addr(void) {
    return (uintptr_t)auth_dispatch;
}

uintptr_t sqlite3apl_trace_addr(void) {
    return (uintptr_t)trace_dispatch;
}

uintptr_t sqlite3apl_progress_addr(void) {
    return (uintptr_t)progress_dispatch;
}

uintptr_t sqlite3apl_update_addr(void) {
    return (uintptr_t)update_dispatch;
}

/* What the shim keeps for a connection: whether a write transaction on it
 * must not be committed, and the commit and rollback hooks the APL side
 * registered. Kept as
 * the connection's client data, so sqlite3 frees it when the connection
 * closes and a new connection at the same address starts without one. */
struct conn {
    int doomed;
    int hooked;
    uintptr_t tag;
    int rb_hooked;
    uintptr_t rb_tag;
};

static struct conn *conn_get(sqlite3 *db, int create) {
    struct conn *c = sqlite3_get_clientdata(db, "sqlite3apl");

    if (!c && create) {
        c = sqlite3_malloc((int)sizeof *c);
        if (c) {
            memset(c, 0, sizeof *c);
            /* On failure sqlite3 has already called the destructor. */
            if (sqlite3_set_clientdata(db, "sqlite3apl", c, sqlite3_free) !=
                SQLITE_OK) {
                c = 0;
            }
        }
    }
    return c;
}

/* The commit hook of every connection that has a record. A transaction in
 * which a comparison could not be made is refused, which sqlite3 turns into a
 * rollback; otherwise the APL side's hook, if there is one, decides. */
static int commit_guard(void *p) {
    struct conn *c = conn_get((sqlite3 *)p, 0);

    if (!c) {
        return 0;
    }
    if (c->doomed) {
        return 1;
    }
    return c->hooked ? commit_dispatch((void *)c->tag) : 0;
}

/* The rollback hook of every connection that has a record. sqlite3 calls it
 * for every way a transaction is rolled back: by statement, by an interrupt,
 * by an error in autocommit, and by commit_guard refusing. The mark is set
 * only while a write transaction is open and such a transaction ends by a
 * commit, which commit_guard refuses, or by a rollback, which comes here, so
 * the mark never reaches another transaction. */
static void rollback_guard(void *p) {
    struct conn *c = conn_get((sqlite3 *)p, 0);

    if (!c) {
        return;
    }
    c->doomed = 0;
    if (c->rb_hooked) {
        rollback_dispatch((void *)c->rb_tag);
    }
}

/* The record, made if need be, with both guards registered. */
static struct conn *conn_guard(sqlite3 *db) {
    struct conn *c = conn_get(db, 1);

    if (c) {
        sqlite3_commit_hook(db, commit_guard, db);
        sqlite3_rollback_hook(db, rollback_guard, db);
    }
    return c;
}

/* Set or remove the APL side's commit hook and rollback hook. The guards
 * stay registered either way. */
int sqlite3apl_commit_hook(sqlite3 *db, uintptr_t tag, int on) {
    struct conn *c;

    if (!db) {
        return SQLITE_MISUSE;
    }
    c = conn_guard(db);
    if (!c) {
        return SQLITE_NOMEM;
    }
    c->hooked = on;
    c->tag = tag;
    return SQLITE_OK;
}

int sqlite3apl_rollback_hook(sqlite3 *db, uintptr_t tag, int on) {
    struct conn *c;

    if (!db) {
        return SQLITE_MISUSE;
    }
    c = conn_guard(db);
    if (!c) {
        return SQLITE_NOMEM;
    }
    c->rb_hooked = on;
    c->rb_tag = tag;
    return SQLITE_OK;
}

struct busy_relay_ctx {
    apl_busy_cb cb;
    int calls;
};

static int busy_relay(void *p, int retries) {
    struct busy_relay_ctx *ctx = p;
    apl_udf_cb saved = udf_cb;
    /* The APL side writes this through its address, with a 4-byte memcpy, so
     * it must stay an int. Initialised to "give up": if the APL relay traps
     * an error it deliberately writes nothing, and this value stands. */
    volatile int decision = 0;
    _Static_assert(sizeof(decision) == 4, "APL pokes this 4 bytes wide");

    /* Guarded like the other five dispatchers. Unreachable through the
     * current APL callers, since sqlite3apl_busy_exec always sets ctx.cb from
     * its own argument, but this was the one dispatcher of six without the
     * check and an unguarded call through a null pointer is not a fault worth
     * leaving to reachability arguments. "Give up" is busy_dispatch's answer
     * for the same case. */
    if (!ctx->cb) {
        return 0;
    }
    ctx->calls++;
    /* Cleared across the APL callback for the same reason udf_dispatch does
     * it: while APL runs, the innermost ⎕NA call is whatever APL calls next,
     * and a user function reached through one that carries no ∇ resolves its
     * trampoline against that call. Without this the busy-handler path keeps
     * the hole udf_invoke closes. */
    udf_cb = 0;
    ctx->cb((uintptr_t)retries, (uintptr_t)(void *)&decision);
    udf_cb = saved;
    return decision;
}

/* A generation number for the APL-side callback registries.
 *
 * A ⎕FIX of sqlite.apln empties that namespace, resetting every registry to
 * empty, while sqlite3 goes on holding the slot indices it was given as pArg.
 * A refilled slot would then dispatch an OLD connection's callback to a NEW
 * APL function: silently the wrong answer, not a crash. The APL side rides
 * this number in the high half of every pArg and refuses a slot whose
 * generation is not the current one.
 *
 * It has to live HERE rather than in APL: an APL variable is precisely what
 * the ⎕FIX destroys. A C static survives only while this image stays mapped,
 * and the ⎕FIX drops every ⎕NA name that holds it, so the first call pins
 * the image for the life of the process. Without the pin the image is
 * unmapped and loaded afresh, the count starts again at 1, and every older
 * connection is left holding the addresses of dispatchers that are gone.
 * Monotonic within one image. A copy of this library at another path is a
 * second image with a count of its own, and may repeat a number: a callback
 * registered through the first still enters the first's dispatchers, whose
 * relay is NULL while the second is in use, so it is refused before any
 * generation is read.
 *
 * A failed pin is not reported: the count is still right until a ⎕FIX. */
uintptr_t sqlite3apl_generation(void) {
    static uintptr_t n = 0;
    static int pinned = 0;
    if (!pinned) {
        Dl_info info;
        if (dladdr((void *)sqlite3apl_generation, &info) && info.dli_fname)
            dlopen(info.dli_fname, RTLD_NOW | RTLD_NODELETE);
        pinned = 1;
    }
    return ++n;
}

/* Address of this library instance's version string. sqlite3_libversion()
 * returns a pointer into libsqlite3's own static data, so two callers that
 * get the same address are provably bound to the same instance. The APL side
 * compares it with what its own binding returns: if the shim and the
 * bindings were linked against different copies, a sqlite3 object made by
 * one would be handed to the other, which is a syserror and not diagnosable
 * after the fact. */
uintptr_t sqlite3apl_version_addr(void) {
    return (uintptr_t)sqlite3_libversion();
}

int sqlite3apl_exec(sqlite3 *db, const char *sql, void *ucb, char **errmsg) {
    apl_udf_cb saved = udf_cb;
    int rc;

    /* THE RULE FOR EVERY OUT-PARAMETER HERE: write it before anything can
     * fail, including before the handle check below. sqlite3 leaves *errmsg
     * untouched on paths that bail early, so without this the APL side reads
     * whatever the slot held and frees it. That the slot happens to arrive
     * zeroed is a property of ⎕NA's >P marshalling, not a guarantee this file
     * should rest on, and the branch is already on record as residual risk:
     * the tests that would have covered it crashed two live interpreters
     * (docs/prs/19.md). sqlite3apl_busy_exec's *calls follows the same rule. */
    if (errmsg) {
        *errmsg = 0;
    }
    /* The entry points refuse a null handle themselves rather than relying on
     * the linked libsqlite3 being built with SQLITE_ENABLE_API_ARMOR. init's
     * version-identity check proves the shim and the bindings share one
     * instance; it says nothing about how that instance was compiled. */
    if (!db) {
        return SQLITE_MISUSE;
    }
    udf_cb = (apl_udf_cb)ucb;
    rc = sqlite3_exec(db, sql, 0, 0, errmsg);
    udf_cb = saved;
    return rc;
}

/* A collating sequence. Unlike every other registration here this one has a
 * context of its own, allocated by sqlite3apl_create_collation and freed by
 * sqlite3 through the destructor it is registered with, because a comparison
 * that cannot be made has to stop the statement and that takes the
 * connection. Sorting on, or building an index from, an answer made up here
 * would be a silent wrong answer that outlives the statement. */
struct coll_ctx {
    sqlite3 *db;
    uintptr_t tag;
};

/* The decision slot starts outside -1..1, and the APL side writes one of
 * those three or nothing. Nothing is what it writes when the function
 * faults, when its answer is not a number, and when the registration is from
 * before the last init; with no relay it is never asked. The relay is the
 * ordinary one, or the compile relay: with statistics from ANALYZE the
 * planner compares against sampled index keys while a statement is compiled.
 * On all of those sqlite3 is asked to interrupt the statement. That is a
 * request: a comparison has no way to fail, and a statement with nothing left
 * to do but finish finishes. So the value returned is the byte order, which
 * is at least an order, and a write transaction open at that moment is marked
 * so that commit_guard refuses it: what was written under a made-up answer
 * does not become durable. */
static int coll_dispatch(void *p, int n1, const void *s1, int n2,
                         const void *s2) {
    struct coll_ctx *c = p;
    struct conn *conn;
    apl_udf_cb ucb = udf_cb;
    apl_udf_cb pcb = prep_cb;
    apl_udf_cb cb = ucb ? ucb : pcb;
    uintptr_t pack[4];
    volatile int decision = 2;
    _Static_assert(sizeof(decision) == 4, "APL pokes this 4 bytes wide");
    int n = n1 < n2 ? n1 : n2;
    int bytes = n ? memcmp(s1, s2, (size_t)n) : 0;

    if (!bytes) {
        bytes = (n1 > n2) - (n1 < n2);
    }
    if (cb) {
        pack[0] = (uintptr_t)n1;
        pack[1] = (uintptr_t)s1;
        pack[2] = (uintptr_t)n2;
        pack[3] = (uintptr_t)s2;
        udf_cb = 0;
        prep_cb = 0;
        cb(c->tag, (uintptr_t)(void *)&decision, (uintptr_t)(void *)pack,
           UDF_COLLATE);
        udf_cb = ucb;
        prep_cb = pcb;
    }
    if (decision < -1 || decision > 1) {
        /* Looked up, not kept in the context: sqlite3 frees a connection's
         * client data before its collations. */
        conn = conn_get(c->db, 0);
        if (conn && sqlite3_txn_state(c->db, 0) == SQLITE_TXN_WRITE) {
            conn->doomed = 1;
        }
        sqlite3_interrupt(c->db);
        return bytes;
    }
    return decision;
}

/* Registers coll_dispatch under name. Allocates the context with
 * sqlite3_malloc; sqlite3 frees it with sqlite3_free when the collation is
 * replaced or deleted or its connection closes. When the registration
 * itself fails sqlite3 does not call the destructor, so it is freed here.
 * The connection's record is made first and the guards registered, without
 * disturbing an APL commit or rollback hook already recorded there. */
int sqlite3apl_create_collation(sqlite3 *db, const char *name, uintptr_t tag) {
    struct coll_ctx *c;
    int rc;

    if (!db) {
        return SQLITE_MISUSE;
    }
    if (!conn_guard(db)) {
        return SQLITE_NOMEM;
    }
    c = sqlite3_malloc((int)sizeof *c);
    if (!c) {
        return SQLITE_NOMEM;
    }
    c->db = db;
    c->tag = tag;
    rc = sqlite3_create_collation_v2(db, name, SQLITE_UTF8, c, coll_dispatch,
                                     sqlite3_free);
    if (rc != SQLITE_OK) {
        sqlite3_free(c);
    }
    return rc;
}

/* sqlite3_prepare_v2 with the compile relay live, and not the ordinary one:
 * see prep_cb. An authorizer and a collation are reached through it. A busy
 * handler or progress handler that sqlite3 calls during the compile finds no
 * relay, as it did when compiling was a raw call. */
int sqlite3apl_prepare_v2(sqlite3 *db, const char *sql, int n,
                          sqlite3_stmt **stmt, const char **tail, void *acb) {
    apl_udf_cb saved = prep_cb;
    int rc;

    if (stmt) {
        *stmt = 0;
    }
    if (tail) {
        *tail = 0;
    }
    if (!db) {
        return SQLITE_MISUSE;
    }
    prep_cb = (apl_udf_cb)acb;
    rc = sqlite3_prepare_v2(db, sql, n, stmt, tail);
    prep_cb = saved;
    return rc;
}

int sqlite3apl_step(sqlite3_stmt *stmt, void *ucb) {
    apl_udf_cb saved = udf_cb;
    int rc;

    if (!stmt) {
        return SQLITE_MISUSE;
    }
    udf_cb = (apl_udf_cb)ucb;
    rc = sqlite3_step(stmt);
    udf_cb = saved;
    return rc;
}

/* sqlite3_reset and sqlite3_finalize with the release relay live. The
 * result is sqlite3's own, unchanged. */
int sqlite3apl_reset(sqlite3_stmt *stmt, void *rcb) {
    apl_udf_cb saved = final_cb;
    int rc;

    final_cb = (apl_udf_cb)rcb;
    rc = sqlite3_reset(stmt);
    final_cb = saved;
    return rc;
}

int sqlite3apl_finalize(sqlite3_stmt *stmt, void *rcb) {
    apl_udf_cb saved = final_cb;
    int rc;

    final_cb = (apl_udf_cb)rcb;
    rc = sqlite3_finalize(stmt);
    final_cb = saved;
    return rc;
}

int sqlite3apl_busy_exec(sqlite3 *db, const char *sql, void *bcb, void *ucb,
                         int *calls) {
    struct busy_relay_ctx ctx;
    apl_udf_cb saved = udf_cb;
    int rc;

    /* Before the handle check, per the rule in sqlite3apl_exec. The check
     * added an early return where this function previously had none, which
     * would otherwise have left *calls unwritten on exactly the path that
     * rule exists for. Unobservable through busy_exec today, since errdb
     * signals on the result code before the wrapper reads calls, but the
     * point of the rule is not to depend on that. */
    if (calls) {
        *calls = 0;
    }
    if (!db) {
        return SQLITE_MISUSE;
    }
    ctx.cb = (apl_busy_cb)bcb;
    ctx.calls = 0;
    udf_cb = (apl_udf_cb)ucb;
    sqlite3_busy_handler(db, busy_relay, &ctx);
    rc = sqlite3_exec(db, sql, 0, 0, 0);
    /* Unconditional, and before every return: the context is a dead stack
     * frame the moment this function exits, and both trampolines are dead
     * with the ⎕NA call. */
    sqlite3_busy_handler(db, 0, 0);
    udf_cb = saved;
    *calls = ctx.calls;
    return rc;
}

/* sqlite3_db_config is variadic: a fixed-arity call from outside C puts the
 * trailing arguments where a named parameter goes, which on arm64 macOS is
 * not where va_arg reads them: measured, such a call answers SQLITE_OK and
 * sets the option from whatever is on the stack. Only for the settings whose arguments are
 * (int, int *); the APL side sends no other. */
int sqlite3apl_db_config(sqlite3 *db, int op, int val, int *out) {
    return sqlite3_db_config(db, op, val, out);
}
