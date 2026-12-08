#define R_NO_REMAP
#include <R.h>
#include <Rinternals.h>
#include <stdlib.h> // for NULL
#include <R_ext/Rdynload.h>
#include <stdint.h> // for uint64_t
#include "fd.h" // for struct pollfd
#include "later.h"
#include "precious.h"
#include "callback_registry_table.h"

// This file registers the native routines and holds the two functions that R
// calls when it loads and unloads the package. Each .Call function is defined
// in the file that holds the code that it calls.

/* .Call calls */
SEXP _later_ensureInitialized(void);
SEXP _later_execCallbacks(SEXP, SEXP, SEXP);
SEXP _later_idle(SEXP);
SEXP _later_execLater(SEXP, SEXP, SEXP);
SEXP _later_cancel(SEXP, SEXP);
SEXP _later_execLater_fd(SEXP, SEXP, SEXP, SEXP, SEXP, SEXP);
SEXP _later_fd_cancel(SEXP);
SEXP _later_nextOpSecs(SEXP);
SEXP _later_testCallbackOrdering(void);
SEXP _later_createCallbackRegistry(SEXP, SEXP);
SEXP _later_deleteCallbackRegistry(SEXP);
SEXP _later_existsCallbackRegistry(SEXP);
SEXP _later_notifyRRefDeleted(SEXP);
SEXP _later_setCurrentRegistryId(SEXP);
SEXP _later_getCurrentRegistryId(void);
SEXP _later_list_queue_(SEXP);
SEXP _later_log_level(SEXP);
SEXP _later_using_ubsan(void);
SEXP _later_new_weakref(SEXP);
SEXP _later_wref_key(SEXP);

static const R_CallMethodDef CallEntries[] = {
  {"_later_ensureInitialized",      (DL_FUNC) &_later_ensureInitialized,      0},
  {"_later_execCallbacks",          (DL_FUNC) &_later_execCallbacks,          3},
  {"_later_idle",                   (DL_FUNC) &_later_idle,                   1},
  {"_later_execLater",              (DL_FUNC) &_later_execLater,              3},
  {"_later_cancel",                 (DL_FUNC) &_later_cancel,                 2},
  {"_later_execLater_fd",           (DL_FUNC) &_later_execLater_fd,           6},
  {"_later_fd_cancel",              (DL_FUNC) &_later_fd_cancel,              1},
  {"_later_nextOpSecs",             (DL_FUNC) &_later_nextOpSecs,             1},
  {"_later_testCallbackOrdering",   (DL_FUNC) &_later_testCallbackOrdering,   0},
  {"_later_createCallbackRegistry", (DL_FUNC) &_later_createCallbackRegistry, 2},
  {"_later_deleteCallbackRegistry", (DL_FUNC) &_later_deleteCallbackRegistry, 1},
  {"_later_existsCallbackRegistry", (DL_FUNC) &_later_existsCallbackRegistry, 1},
  {"_later_notifyRRefDeleted",      (DL_FUNC) &_later_notifyRRefDeleted,      1},
  {"_later_setCurrentRegistryId",   (DL_FUNC) &_later_setCurrentRegistryId,   1},
  {"_later_getCurrentRegistryId",   (DL_FUNC) &_later_getCurrentRegistryId,   0},
  {"_later_list_queue_",            (DL_FUNC) &_later_list_queue_,            1},
  {"_later_log_level",              (DL_FUNC) &_later_log_level,              1},
  {"_later_using_ubsan",            (DL_FUNC) &_later_using_ubsan,            0},
  {"_later_new_weakref",            (DL_FUNC) &_later_new_weakref,            1},
  {"_later_wref_key",               (DL_FUNC) &_later_wref_key,               1},
  {NULL, NULL, 0}
};

uint64_t execLaterNative2(void (*)(void*), void*, double, int);
int execLaterFdNative(void (*)(int *, void *), void *, int, struct pollfd *, double, int);
int apiVersion(void);

void R_init_later(DllInfo *dll) {
  R_registerRoutines(dll, NULL, CallEntries, NULL, NULL);
  // TRUE, so that R finds R_unload_later(): it looks for that function by
  // name in the shared object, and with FALSE it never calls it.
  R_useDynamicSymbols(dll, TRUE);
  R_forceSymbols(dll, TRUE);
  R_RegisterCCallable("later", "execLaterNative2", (DL_FUNC)&execLaterNative2);
  R_RegisterCCallable("later", "execLaterFdNative",(DL_FUNC)&execLaterFdNative);
  R_RegisterCCallable("later", "apiVersion",       (DL_FUNC)&apiVersion);

  // R calls this function on the main thread, before any other code of the
  // package can run. So no thread can find the list, a mutex or a condition
  // variable before it is ready. An error here makes the load fail.
  later_precious_init();
  if (registry_table_init() != 0) {
    Rf_error("later: could not initialize the callback registry table");
  }
#ifndef _WIN32
  if (later_posix_init() != 0) {
    Rf_error("later: could not initialize the timer");
  }
#endif
}

// R calls this function from library.dynam.unload(), which is what
// pkgload::load_all() and devtools::test() use each time that they load the
// package again. The code of the package is not in memory afterwards. So
// nothing may be left that calls it: not the timer thread, and not R's input
// handlers.
void R_unload_later(DllInfo *dll) {
  (void) dll;
#ifndef _WIN32
  later_posix_fini();
#endif
  // The functions of the callbacks that are still in a queue can now be
  // collected.
  later_precious_fini();
}
