/* A loadable extension for the test suite, and nothing else.
 *
 * Three entry points, each a different outcome of sqlite3_load_extension:
 * the default one registers hello(), a named one registers hello2(), and a
 * third refuses with a message of its own, allocated as sqlite3 requires so
 * that the caller's sqlite3_free is the right release. */
#include <sqlite3ext.h>
SQLITE_EXTENSION_INIT1

static void hello(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
    (void)argc; (void)argv;
    sqlite3_result_text(ctx, "hello", -1, SQLITE_STATIC);
}

static void hello2(sqlite3_context *ctx, int argc, sqlite3_value **argv) {
    (void)argc; (void)argv;
    sqlite3_result_text(ctx, "hello again", -1, SQLITE_STATIC);
}

int sqlite3_extension_init(sqlite3 *db, char **pzErrMsg,
                           const sqlite3_api_routines *pApi) {
    (void)pzErrMsg;
    SQLITE_EXTENSION_INIT2(pApi);
    return sqlite3_create_function(db, "hello", 0, SQLITE_UTF8, 0, hello, 0, 0);
}

int helloext_second(sqlite3 *db, char **pzErrMsg,
                    const sqlite3_api_routines *pApi) {
    (void)pzErrMsg;
    SQLITE_EXTENSION_INIT2(pApi);
    return sqlite3_create_function(db, "hello2", 0, SQLITE_UTF8, 0, hello2, 0, 0);
}

int helloext_refuses(sqlite3 *db, char **pzErrMsg,
                     const sqlite3_api_routines *pApi) {
    (void)db;
    SQLITE_EXTENSION_INIT2(pApi);
    *pzErrMsg = sqlite3_mprintf("helloext says no");
    return SQLITE_ERROR;
}
