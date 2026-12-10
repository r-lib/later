#include "later.h"
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <R_ext/Random.h>
#include "debug.h"
#include "precious.h"

#include "callback_registry.h"
#include "callback_registry_table.h"

#include "interrupt.h"

// The number of execCallbacks() calls that are running callbacks at this
// moment. More than 1 when a callback calls run_now().
static size_t exec_callbacks_reentrancy_count = 0;


// ============================================================================
// Arguments of .Call functions
// ============================================================================

int arg_int(SEXP x, const char *name) {
  if (Rf_xlength(x) == 1) {
    switch (TYPEOF(x)) {
    case INTSXP:
      return INTEGER(x)[0];
    case LGLSXP:
      return LOGICAL(x)[0];
    case REALSXP: {
      const double value = REAL(x)[0];
      // NaN fails both comparisons.
      if (!(value > (double) INT_MIN - 1 && value < (double) INT_MAX + 1))
        return NA_INTEGER;
      return (int) value;
    }
    default:
      break;
    }
  }
  Rf_errorcall(R_NilValue, "`%s` must be a single number.", name);
  return 0; // Not reached.
}

double arg_double(SEXP x, const char *name) {
  if (Rf_xlength(x) == 1) {
    switch (TYPEOF(x)) {
    case REALSXP:
      return REAL(x)[0];
    case INTSXP:
      return INTEGER(x)[0] == NA_INTEGER ? NA_REAL : (double) INTEGER(x)[0];
    case LGLSXP:
      return LOGICAL(x)[0] == NA_LOGICAL ? NA_REAL : (double) LOGICAL(x)[0];
    default:
      break;
    }
  }
  Rf_errorcall(R_NilValue, "`%s` must be a single number.", name);
  return 0; // Not reached.
}

int arg_lgl(SEXP x, const char *name) {
  if (Rf_xlength(x) == 1) {
    switch (TYPEOF(x)) {
    case LGLSXP:
      return LOGICAL(x)[0] != 0;
    case INTSXP:
      return INTEGER(x)[0] != 0;
    case REALSXP:
      // NaN is not equal to 0, so NA counts as true.
      return REAL(x)[0] != 0;
    default:
      break;
    }
  }
  Rf_errorcall(R_NilValue, "`%s` must be a single logical value.", name);
  return 0; // Not reached.
}

const char *arg_string(SEXP x, const char *name) {
  if (TYPEOF(x) != STRSXP || XLENGTH(x) != 1)
    Rf_errorcall(R_NilValue, "`%s` must be a single string.", name);
  return CHAR(STRING_ELT(x, 0));
}


// ============================================================================
// Top level
// ============================================================================

// Returns number of frames on the call stack. Basically just a wrapper for
// base::sys.nframe(). Note that this can report that an error occurred if the
// user sends an interrupt while the `sys.nframe()` function is running. I
// believe that the only reason that it should set errorOccurred is because of
// a user interrupt.
static int sys_nframe(void) {
  ASSERT_MAIN_THREAD()
  SEXP e, result;
  int errorOccurred, value;

  BEGIN_SUSPEND_INTERRUPTS {
    PROTECT(e = Rf_lang1(Rf_install("sys.nframe")));
    PROTECT(result = R_tryEval(e, R_BaseEnv, &errorOccurred));

    if (errorOccurred) {
      value = -1;
    } else {
      value = INTEGER(result)[0];
    }

    UNPROTECT(2);
  } END_SUSPEND_INTERRUPTS;

  return value;
}

// Returns 1 if execCallbacks is not executing and sys.nframe() returns 0.
//
// If sys.nframe() could not be evaluated, the answer is 0 and not an R error:
// the callers are R's input handler and a window procedure, and an error must
// not leave either of them. They ask again a moment later.
int at_top_level(void) {
  ASSERT_MAIN_THREAD()
  if (exec_callbacks_reentrancy_count != 0)
    return 0;

  return sys_nframe() == 0;
}


// ============================================================================
// Current registry/event loop
// ============================================================================
//
// In the R code, the term "loop" is used. In the C code, the terms "loop"
// and "registry" are both used. "Loop" is usually used when interfacing with
// R-facing event loop, and "registry" is usually used when interfacing with
// the implementation, which uses a callback registry.
//
// The current registry is kept track of entirely in C, and not in R
// (although it can be queried from R). This is because when running a loop
// with children, it sets the current loop as it runs each of the children,
// and to do so in R would require calling back into R for each child, which
// would impose more overhead.

static int current_registry;

SEXP _later_setCurrentRegistryId(SEXP id) {
  ASSERT_MAIN_THREAD()
  current_registry = arg_int(id, "id");
  return R_NilValue;
}

SEXP _later_getCurrentRegistryId(void) {
  ASSERT_MAIN_THREAD()
  return Rf_ScalarInteger(current_registry);
}


// ============================================================================
// Callback registry functions
// ============================================================================

// This deletes a CallbackRegistry and deregisters it as a child of its
// parent. Any children of this registry are orphaned -- they no longer have a
// parent. (Maybe this should be an option?) The callbacks that are still in
// its queue are destroyed and never run.
SEXP _later_deleteCallbackRegistry(SEXP loop_id) {
  ASSERT_MAIN_THREAD()
  const int id = arg_int(loop_id, "loop_id");
  if (id == GLOBAL_LOOP) {
    Rf_errorcall(R_NilValue, "Can't destroy global loop.");
  }
  if (id == current_registry) {
    Rf_errorcall(R_NilValue, "Can't destroy current loop.");
  }

  return Rf_ScalarLogical(registry_table_remove(id));
}

// This is called when the R loop handle is GC'd.
SEXP _later_notifyRRefDeleted(SEXP loop_id) {
  ASSERT_MAIN_THREAD()
  const int id = arg_int(loop_id, "loop_id");
  if (id == GLOBAL_LOOP) {
    Rf_errorcall(R_NilValue, "Can't notify that reference to global loop is deleted.");
  }
  if (id == current_registry) {
    Rf_errorcall(R_NilValue, "Can't notify that reference to current loop is deleted.");
  }

  return Rf_ScalarLogical(registry_table_notify_r_ref_deleted(id));
}

SEXP _later_createCallbackRegistry(SEXP id, SEXP parent_id) {
  ASSERT_MAIN_THREAD()
  const int loop = arg_int(id, "id");
  const int parent = arg_int(parent_id, "parent_id");

  // The table does not raise the error itself: it holds its mutex when it
  // finds the problem.
  switch (registry_table_create(loop, parent)) {
  case REGISTRY_CREATE_OK:
    break;
  case REGISTRY_CREATE_EXISTS:
    Rf_errorcall(R_NilValue, "Can't create event loop %d because it already exists.", loop);
    break;
  case REGISTRY_CREATE_NO_PARENT:
    Rf_errorcall(R_NilValue, "Can't create registry. Parent with id %d does not exist.", parent);
    break;
  case REGISTRY_CREATE_NO_MEMORY:
    Rf_errorcall(R_NilValue, "Can't create event loop %d: out of memory.", loop);
    break;
  }
  return R_NilValue;
}

SEXP _later_existsCallbackRegistry(SEXP id) {
  ASSERT_MAIN_THREAD()
  return Rf_ScalarLogical(registry_table_exists(arg_int(id, "id")));
}

SEXP _later_list_queue_(SEXP id) {
  ASSERT_MAIN_THREAD()
  SEXP out = registry_table_list(arg_int(id, "id"));
  if (out == R_NilValue) {
    Rf_errorcall(R_NilValue, "CallbackRegistry does not exist.");
  }
  return out;
}


// ============================================================================
// Running callbacks
// ============================================================================
//
// A callback can raise an R error, and an R error is a longjmp. So everything
// that has to be put back after the callbacks have run is put back by
// exec_cleanup(), which R calls when exec_body() returns and also when a
// longjmp leaves it.
//
// A callback can also remove any loop except the one that is current: with
// destroy_loop(), or with run_now(), which removes loops that have no R
// handle and have become empty. So this code keeps loop ids and never a
// pointer to a registry.

typedef struct {
  int loop_id;
  int run_all;
  // Callbacks that are due at this time run. Callbacks that are scheduled
  // while this call runs are later than it, and wait for the next call.
  Timestamp now;
  // The current registry before the call.
  int saved_registry;
  // The callback that is running. It has left its queue, so it is ours to
  // destroy.
  Callback current;
  int has_current;
} ExecCtx;

// Executes the callbacks of a single event loop, then those of its children.
static void exec_one(ExecCtx *ctx, int id, int run_all) {
  ASSERT_MAIN_THREAD()

  // Set current loop for the duration of this function.
  const int prev = current_registry;
  current_registry = id;

  do {
    // We only take one at a time, because we don't want to lose callbacks if
    // one of the callbacks throws an error. This also looks the loop up each
    // time: the result is 0 when nothing is due, and when the callback that
    // just ran removed this loop.
    if (!registry_table_pop(id, &ctx->now, &ctx->current)) {
      break;
    }
    ctx->has_current = 1;

    // This line may throw errors!
    callback_invoke(&ctx->current);

    ctx->has_current = 0;
    callback_destroy(&ctx->current);
  } while (run_all);

  // Run the children in order of id. Take only those that exist at this
  // point: `last` is -1 if there are none, or if this loop is gone.
  const int last = registry_table_last_child(id);
  int child = -1;
  while ((child = registry_table_next_child(id, child)) >= 0 && child <= last) {
    exec_one(ctx, child, 1);
  }

  // If a callback raised an error, this line does not run, and exec_cleanup()
  // restores the value from before the whole call.
  current_registry = prev;
}

static SEXP exec_body(void *data) {
  ExecCtx *ctx = (ExecCtx *) data;
  exec_one(ctx, ctx->loop_id, ctx->run_all);
  return R_NilValue;
}

static void exec_cleanup(void *data, Rboolean jump) {
  (void) jump;
  ExecCtx *ctx = (ExecCtx *) data;

  current_registry = ctx->saved_registry;
  exec_callbacks_reentrancy_count--;
  if (ctx->has_current) {
    ctx->has_current = 0;
    callback_destroy(&ctx->current);
  }

  // This is the last statement because it is the only one that can allocate,
  // and so fail: the state above is already correct if it does.
  PutRNGstate();
}

// Execute callbacks for an event loop and its children.
int execCallbacks(double timeoutSecs, int runAll, int loop_id) {
  ASSERT_MAIN_THREAD()
  if (!registry_table_exists(loop_id)) {
    Rf_errorcall(R_NilValue, "CallbackRegistry does not exist.");
  }

  if (!registry_table_wait(loop_id, timeoutSecs)) {
    return 0;
  }

  ExecCtx ctx;
  ctx.loop_id = loop_id;
  ctx.run_all = runAll;
  ctx.now = timestamp_now();
  ctx.saved_registry = current_registry;
  ctx.has_current = 0;

  SEXP cont = PROTECT(R_MakeUnwindCont());

  // execCallbacks can be called directly from C code, and the callbacks may
  // use R's random number generator, so the state of the generator is read
  // here and written back in exec_cleanup(). This call can raise an error,
  // for example if .Random.seed is not valid. Nothing has changed yet.
  GetRNGstate();

  exec_callbacks_reentrancy_count++;
  R_UnwindProtect(exec_body, &ctx, exec_cleanup, &ctx, cont);
  UNPROTECT(1);

  // Call this now, in case any CallbackRegistries which have no R references
  // have emptied.
  registry_table_prune();
  return 1;
}

SEXP _later_execCallbacks(SEXP timeoutSecs, SEXP runAll, SEXP loop_id) {
  const double timeout = arg_double(timeoutSecs, "timeoutSecs");
  const int run_all = arg_lgl(runAll, "all");
  const int loop = arg_int(loop_id, "loop_id");
  return Rf_ScalarLogical(execCallbacks(timeout, run_all, loop));
}

// This function is called from the input handler on Unix, or the Windows
// equivalent, through exec_callbacks_for_top_level_swallow(). It may raise
// R errors.
//
// Invoke execCallbacks up to 20 times. At the first iteration where no work is
// done, terminate. We call this from the top level instead of just calling
// execCallbacks because the top level only gets called occasionally (every 10's
// of ms), so tasks that generate other tasks will execute surprisingly slowly.
//
// Example:
// promise_map(1:1000, function(i) {
//   message(i)
//   promise_resolve(i)
// })
int execCallbacksForTopLevel(void) {
  int any = 0;
  for (size_t i = 0; i < 20; i++) {
    if (!execCallbacks(0, 1, GLOBAL_LOOP))
      return any;
    any = 1;
  }
  return any;
}

static SEXP top_level_body(void *data) {
  (void) data;
  execCallbacksForTopLevel();
  return R_NilValue;
}

static void swallow_cleanup(void *data, Rboolean jump) {
  // Leave R's unwind here and do not continue it. When R calls a cleanup
  // function it has already ended the context of R_UnwindProtect() and
  // restored its own stacks to their state at that call, so this is safe. A
  // C++ catch block that ends an Rcpp::LongjumpException does the same.
  if (jump)
    longjmp(*(jmp_buf *) data, 1);
}

// R_ToplevelExec() would also stop the error here. But it runs its function
// with no calling handlers, so the callbacks would not see the handlers that
// globalCallingHandlers() set.
int exec_callbacks_for_top_level_swallow(void) {
  ASSERT_MAIN_THREAD()
  jmp_buf jb;
  SEXP cont = PROTECT(R_MakeUnwindCont());
  if (setjmp(jb) == 0) {
    R_UnwindProtect(top_level_body, NULL, swallow_cleanup, &jb, cont);
    UNPROTECT(1);
    return 1;
  }
  // R has printed the error already.
  REprintf("later: exception occurred while executing callback.\n");
  UNPROTECT(1);
  return 0;
}

SEXP _later_idle(SEXP loop_id, SEXP recursive) {
  ASSERT_MAIN_THREAD()
  const int loop = arg_int(loop_id, "loop_id");
  const int rec = arg_lgl(recursive, "recursive");
  if (!registry_table_exists(loop)) {
    Rf_errorcall(R_NilValue, "CallbackRegistry does not exist.");
  }
  return Rf_ScalarLogical(registry_table_empty(loop, rec));
}


// ============================================================================
// Scheduling callbacks
// ============================================================================

static int initialized = 0;

void ensureInitialized(void) {
  if (initialized) {
    return;
  }
  REGISTER_MAIN_THREAD()

  // Note that the global registry is not created here, but in R, from the
  // .onLoad function.
  current_registry = GLOBAL_LOOP;

  // Call the platform-specific initialization for the mechanism that runs the
  // event loop when the console is idle.
  ensureAutorunnerInitialized();
  initialized = 1;
}

SEXP _later_ensureInitialized(void) {
  ensureInitialized();
  return R_NilValue;
}

SEXP _later_execLater(SEXP callback, SEXP delaySecs, SEXP loop_id) {
  ASSERT_MAIN_THREAD()
  if (!Rf_isFunction(callback)) {
    Rf_errorcall(R_NilValue, "`callback` must be a function.");
  }
  const double delay = arg_double(delaySecs, "delay");
  const int loop = arg_int(loop_id, "loop_id");
  ensureInitialized();

  // Protect the function before the registry takes its mutex: this allocates.
  SEXP node = later_preserve(callback);
  const uint64_t callback_id = do_exec_later_r(loop, callback, node, delay, 1);
  if (callback_id == 0) {
    later_release(node);
    if (!registry_table_exists(loop)) {
      Rf_errorcall(R_NilValue, "CallbackRegistry does not exist.");
    }
    Rf_errorcall(R_NilValue, "Can't schedule callback: out of memory.");
  }

  // We have to convert it to a string in order to maintain 64-bit precision,
  // since R doesn't support 64 bit integers.
  char buf[32];
  snprintf(buf, sizeof(buf), "%" PRIu64, callback_id);
  return Rf_mkString(buf);
}

static int cancel_id(uint64_t callback_id, int loop_id) {
  ASSERT_MAIN_THREAD()
  return registry_table_cancel(loop_id, callback_id);
}

SEXP _later_cancel(SEXP callback_id_s, SEXP loop_id) {
  ASSERT_MAIN_THREAD()
  const char *s = arg_string(callback_id_s, "callback_id_s");
  const int loop = arg_int(loop_id, "loop_id");

  // The input is good if it is a number with no other text after it, and
  // the number is not too large.
  char *end;
  errno = 0;
  const unsigned long long callback_id = strtoull(s, &end, 10);
  if (end == s || *end != '\0' || errno == ERANGE) {
    return Rf_ScalarLogical(0);
  }

  return Rf_ScalarLogical(cancel_id((uint64_t) callback_id, loop));
}

SEXP _later_nextOpSecs(SEXP loop_id) {
  ASSERT_MAIN_THREAD()
  const int loop = arg_int(loop_id, "loop_id");
  if (!registry_table_exists(loop)) {
    Rf_errorcall(R_NilValue, "CallbackRegistry does not exist.");
  }

  Timestamp next;
  if (!registry_table_next_timestamp(loop, 1, &next)) {
    return Rf_ScalarReal(R_PosInf);
  }
  const Timestamp now = timestamp_now();
  return Rf_ScalarReal(timestamp_diff_secs(&next, &now));
}


// ============================================================================
// C API: see inst/include/later_api.h
// ============================================================================

// Schedules a C function to execute on a specific event loop. Returns
// callback ID on success, or 0 on error. Can be called on any thread.
uint64_t execLaterNative2(void (*func)(void*), void* data, double delaySecs, int loop_id) {
  ensureInitialized();
  return do_exec_later_c(loop_id, func, data, delaySecs, 1);
}

int apiVersion(void) {
  return LATER_DLL_API_VERSION;
}
