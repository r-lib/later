#ifndef _LATER_H_
#define _LATER_H_

#include <stdint.h>
#define R_NO_REMAP
#include <Rinternals.h>

// This should be kept in sync with LATER_H_API_VERSION in
// inst/include/later_api.h. Whenever the interface between
// inst/include/later_api.h and the code in src/ changes, these values
// should be incremented.
#define LATER_DLL_API_VERSION 3

#define GLOBAL_LOOP 0

// Returns 1 if no R code is on the call stack and no callbacks are being
// executed. Main thread only.
int at_top_level(void);

int execCallbacks(double timeoutSecs, int runAll, int loop_id);
int execCallbacksForTopLevel(void);

// Runs the global loop for the platform-specific code that drives it when the
// console is idle. An R error or interrupt that a callback raises ends the run
// and goes no further: this function always returns. Returns 0 if that
// happened. Main thread only.
int exec_callbacks_for_top_level_swallow(void);

void ensureInitialized(void);

// ============================================================================
// Arguments of .Call functions
// ============================================================================
//
// Each one checks an argument that came from R and raises an R error, with
// no call, if it is not a vector of length 1 of the right type. `name` is the
// name of the argument in the error message.

// An integer, double or logical vector. A double is truncated. NA, and a
// double that an int cannot hold, give NA_INTEGER.
int arg_int(SEXP x, const char *name);
// An integer, double or logical vector. NA gives NA_REAL.
double arg_double(SEXP x, const char *name);
// A character vector. The result is valid for as long as `x` is.
const char *arg_string(SEXP x, const char *name);

// ============================================================================
// Platform-specific functions, implemented in later_posix.c and later_win32.c
// ============================================================================

void ensureAutorunnerInitialized(void);

// These schedule a callback on a loop, as registry_table_schedule_r() and
// registry_table_schedule_c() do, and return what those return. If
// `resetTimer`, they then make sure that the global loop runs when the
// callback is due and the console is idle.
//
// do_exec_later_r(): `node` is what later_preserve(callback) returned. If the
// result is 0, the caller still owns `node` and must release it. Main thread
// only.
uint64_t do_exec_later_r(int loop_id, SEXP callback, SEXP node, double delaySecs, int resetTimer);
// do_exec_later_c(): can be called on any thread.
uint64_t do_exec_later_c(int loop_id, void (*callback)(void *), void *data, double delaySecs, int resetTimer);

#ifndef _WIN32
// Call once, from R_init_later(). Returns 0 on success.
int later_posix_init(void);
// Call once, from R_unload_later(). Stops the timer thread, waits for it to
// end, and removes the input handlers. Main thread only.
void later_posix_fini(void);
#endif

#endif // _LATER_H_
