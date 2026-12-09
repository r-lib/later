#include "fd.h"
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "later.h"
#include "callback_registry_table.h"
#include "debug.h"
#include "precious.h"

// later_fd() starts a thread that polls a set of file descriptors (a "wait").
// When one of them is ready, or the time is up, the thread schedules a
// callback on the event loop, and the callback runs the function of the user
// on the main thread.

// ============================================================================
// FdHandle
// ============================================================================
//
// The state of one wait that more than one party needs: the wait thread, the
// callback on the main thread and, for an R function, the external pointer
// that the canceller in R holds. Each party holds one reference.
//
// `active` is 1 while the wait is pending. The party that changes it to 0
// decides what happens: the callback runs the function, or fd_cancel()
// cancels the wait. For an R function, both of them are on the main thread,
// and the one that changes `active` also releases `node`. So the function is
// released exactly once, and never on the wait thread, which must not call
// the R API.

typedef struct {
  _Atomic int refcount;
  _Atomic int active;
  // The node of the R function in the precious list. NULL for a native
  // function, and after the R function is released. Main thread only.
  SEXP node;
} FdHandle;

static FdHandle *fd_handle_create(void) {
  FdHandle *handle = malloc(sizeof(FdHandle));
  if (handle == NULL)
    return NULL;
  atomic_init(&handle->refcount, 1);
  atomic_init(&handle->active, 1);
  handle->node = NULL;
  return handle;
}

static void fd_handle_incref(FdHandle *handle) {
  atomic_fetch_add(&handle->refcount, 1);
}

// Frees the handle when the last reference goes. Does not touch `node`, so
// it can be called on any thread.
static void fd_handle_decref(FdHandle *handle) {
  if (atomic_fetch_sub(&handle->refcount, 1) == 1)
    free(handle);
}

// Changes `active` from 1 to 0. Returns 0, with nothing changed, if it was 0
// already.
static int fd_handle_deactivate(FdHandle *handle) {
  int expected = 1;
  return atomic_compare_exchange_strong(&handle->active, &expected, 0);
}

// Call after fd_handle_deactivate() returned 1 for the wait of an R function.
// Main thread only.
static void fd_handle_release_node(FdHandle *handle) {
  ASSERT_MAIN_THREAD()
  later_release(handle->node);
  handle->node = NULL;
}

// The finalizer of the external pointer.
static void fd_handle_finalizer(SEXP xptr) {
  FdHandle *handle = (FdHandle *) R_ExternalPtrAddr(xptr);
  if (handle == NULL)
    return;
  R_ClearExternalPtr(xptr);
  fd_handle_decref(handle);
}


// ============================================================================
// ThreadArgs
// ============================================================================
//
// What the wait thread works on. It is one block of memory: the struct, then
// `num_fds` pollfd structs, then `num_fds` ints.
//
// There is one owner at a time. The thread that creates the wait owns it
// until pthread_create() succeeds. Then the wait thread owns it. Then, if the
// callback is scheduled, the callback owns it. The wait thread and the main
// thread never use it at the same time.
//
// It holds the id of the loop and not a pointer to its registry: the loop
// can be removed while the wait is pending.

typedef struct {
  FdHandle *handle;
  Timestamp timeout;
  int loop;
  // Whether the function is an R function. The wait thread reads this and
  // not handle->node, which belongs to the main thread.
  int is_r;
  void (*native_func)(int *, void *);
  void *native_data;
  int num_fds;
  // One for each file descriptor: 0 (not ready), 1 (ready) or NA_INTEGER
  // (invalid, or the poll failed). Points to the memory after `fds`.
  int *results;
  struct pollfd fds[];
} ThreadArgs;

// Creates the ThreadArgs of a wait and adds the wait to the count of its
// loop. Returns NULL, with nothing changed, if the loop does not exist or
// memory could not be allocated. The caller sets the function and fills
// `fds`. Can be called on any thread.
static ThreadArgs *thread_args_create(int num_fds, double timeout, int loop) {
  const size_t n = (size_t) num_fds;
  const size_t each = sizeof(struct pollfd) + sizeof(int);
  if (n > (SIZE_MAX - sizeof(ThreadArgs)) / each)
    return NULL;

  FdHandle *handle = fd_handle_create();
  // Zeroed, so every result is 0 and every revents is 0.
  ThreadArgs *args = calloc(1, sizeof(ThreadArgs) + n * each);
  if (handle == NULL || args == NULL || !registry_table_fd_waits_add(loop, 1)) {
    free(handle);
    free(args);
    return NULL;
  }

  if (timeout > 3e10) {
    timeout = 3e10; // "1000 years ought to be enough for anybody" --Bill Gates
  } else if (timeout < 0) {
    timeout = 1; // curl_multi_timeout() uses -1 to denote a default we set at 1s
  }

  args->handle = handle;
  args->timeout = timestamp_future(timeout);
  args->loop = loop;
  args->num_fds = num_fds;
  // A pollfd starts with an int or a SOCKET, so memory that is aligned for
  // a pollfd is aligned for an int.
  args->results = (int *) (args->fds + n);
  return args;
}

// The opposite of thread_args_create(). Makes no R API call, so it can be
// called on any thread.
static void thread_args_destroy(ThreadArgs *args) {
  // Does nothing if the loop was removed during the wait.
  registry_table_fd_waits_add(args->loop, -1);
  fd_handle_decref(args->handle);
  free(args);
}


// ============================================================================
// Callbacks: these run on the main thread
// ============================================================================

// Runs the function of the user with the results of the wait.
//
// The function can raise an R error, which is a longjmp. So this frees the
// ThreadArgs before it calls the function, and keeps what the call needs on
// R's protect stack. If the free came after the call, an error would skip it,
// and the loop would count this wait for ever and never be empty again.
static void later_callback(void *arg) {
  ASSERT_MAIN_THREAD()
  ThreadArgs *args = (ThreadArgs *) arg;

  // If `active` is 0, the wait was cancelled after the wait thread last
  // looked. fd_cancel() released the function.
  if (!fd_handle_deactivate(args->handle)) {
    thread_args_destroy(args);
    return;
  }

  const int n = args->num_fds;
  if (args->is_r) {
    SEXP func = PROTECT(TAG(args->handle->node));
    SEXP results = PROTECT(Rf_allocVector(LGLSXP, n));
    // NA_INTEGER and NA_LOGICAL are the same value.
    if (n)
      memcpy(LOGICAL(results), args->results, (size_t) n * sizeof(int));
    fd_handle_release_node(args->handle);
    thread_args_destroy(args);

    SEXP call = PROTECT(Rf_lang2(func, results));
    Rf_eval(call, R_GlobalEnv);
    UNPROTECT(3);
  } else {
    void (*func)(int *, void *) = args->native_func;
    void *data = args->native_data;
    SEXP results = PROTECT(Rf_allocVector(INTSXP, n));
    if (n)
      memcpy(INTEGER(results), args->results, (size_t) n * sizeof(int));
    thread_args_destroy(args);

    // The function is C++ and can throw. This file is C, so the call goes
    // through the C++ shim, which turns an exception into an R error.
    later_invoke_native_fd(func, n ? INTEGER(results) : NULL, data);
    UNPROTECT(1);
  }
}

// Ends the wait of an R function without a call to the function. The wait
// thread schedules this on the global loop when the loop of the wait was
// removed: the function has to be released, and only the main thread can do
// that.
static void fd_release_callback(void *arg) {
  ASSERT_MAIN_THREAD()
  ThreadArgs *args = (ThreadArgs *) arg;
  if (fd_handle_deactivate(args->handle))
    fd_handle_release_node(args->handle);
  thread_args_destroy(args);
}


// ============================================================================
// The wait thread
// ============================================================================

// CONSIDER: if necessary to add method for HANDLES on Windows. Would be different code to SOCKETs.
// TODO: implement re-usable background thread.
static void *wait_thread(void *arg) {

  // Nothing joins this thread. It is detached here and nowhere else.
  pthread_detach(pthread_self());

  ThreadArgs *args = (ThreadArgs *) arg;

  int ready;
  Timestamp now = timestamp_now();
  double waitFor = fmax(timestamp_diff_secs(&args->timeout, &now), 0);
  do {
    // Never wait for longer than ~1 second so we can check for cancellation
    waitFor = fmin(waitFor, 1.024);
    ready = LATER_POLL_FUNC(args->fds, (LATER_NFDS_T) args->num_fds, (int) (waitFor * 1000));
    if (!atomic_load(&args->handle->active)) {
      // Cancelled. fd_cancel() released the R function on the main thread.
      // No callback is scheduled, so the loop can become empty.
      thread_args_destroy(args);
      return NULL;
    }
    if (ready) break;
    now = timestamp_now();
  } while ((waitFor = timestamp_diff_secs(&args->timeout, &now)) > 0);

  if (ready > 0) {
    for (int i = 0; i < args->num_fds; i++) {
      const short revents = args->fds[i].revents;
      args->results[i] = revents == 0 ? 0 : revents & (POLLIN | POLLOUT) ? 1 : NA_INTEGER;
    }
  } else if (ready < 0) {
    for (int i = 0; i < args->num_fds; i++) {
      args->results[i] = NA_INTEGER;
    }
  }

  // If this succeeds, the callback owns `args`, and it can run and free
  // `args` at once: do not use `args` afterwards.
  if (do_exec_later_c(args->loop, later_callback, args, 0, 1))
    return NULL;

  // Nothing was scheduled. The loop was removed during the wait, or there
  // is no memory.
  if (args->is_r) {
    if (do_exec_later_c(GLOBAL_LOOP, fd_release_callback, args, 0, 1))
      return NULL;
    // That failed as well. The R function stays protected, unless
    // fd_cancel() is called later: this thread cannot release it.
  }
  thread_args_destroy(args);
  return NULL;

}


// ============================================================================
// Starting and cancelling a wait
// ============================================================================

// A vector of file descriptors, as an integer vector.
static SEXP fd_vector(SEXP x, const char *name) {
  if (!Rf_isNumeric(x))
    Rf_errorcall(R_NilValue, "`%s` must be a numeric vector.", name);
  return Rf_coerceVector(x, INTSXP);
}

static struct pollfd *fill_pollfds(struct pollfd *pfd, SEXP fds, short events) {
  const R_xlen_t n = XLENGTH(fds);
  const int *values = INTEGER(fds);
  for (R_xlen_t i = 0; i < n; i++, pfd++) {
    pfd->fd = values[i];
    pfd->events = events;
    pfd->revents = 0;
  }
  return pfd;
}

// Returns an external pointer to give to fd_cancel().
//
// Everything that can raise an R error, which is everything that allocates R
// memory, comes before the wait is created. After that, the only failure is
// that of pthread_create(), so no error path has to stop a thread that runs.
SEXP _later_execLater_fd(SEXP callback, SEXP readfds, SEXP writefds, SEXP exceptfds, SEXP timeoutSecs, SEXP loop_id) {
  ASSERT_MAIN_THREAD()

  if (!Rf_isFunction(callback))
    Rf_errorcall(R_NilValue, "`callback` must be a function.");
  const int loop = arg_int(loop_id, "loop_id");

  SEXP rfds = PROTECT(fd_vector(readfds, "readfds"));
  SEXP wfds = PROTECT(fd_vector(writefds, "writefds"));
  SEXP efds = PROTECT(fd_vector(exceptfds, "exceptfds"));
  const double total = (double) XLENGTH(rfds) + (double) XLENGTH(wfds) + (double) XLENGTH(efds);
  if (total > INT_MAX)
    Rf_errorcall(R_NilValue, "Too many file descriptors.");
  const int num_fds = (int) total;

  // Only the first element is used, and only if there is something to wait
  // for.
  if (!Rf_isNumeric(timeoutSecs) || (num_fds && XLENGTH(timeoutSecs) < 1))
    Rf_errorcall(R_NilValue, "`timeout` must be a number.");
  const double timeout = num_fds ? Rf_asReal(timeoutSecs) : 0;

  // The external pointer gets its address later. The finalizer does nothing
  // if it never does.
  SEXP xptr = PROTECT(R_MakeExternalPtr(NULL, R_NilValue, R_NilValue));
  R_RegisterCFinalizerEx(xptr, fd_handle_finalizer, FALSE);
  SEXP node = later_preserve(callback);

  // No R error can happen from here to the end of the function, except the
  // ones that are raised here.
  ThreadArgs *args = thread_args_create(num_fds, timeout, loop);
  if (args == NULL) {
    later_release(node);
    if (!registry_table_exists(loop))
      Rf_errorcall(R_NilValue, "CallbackRegistry does not exist.");
    Rf_errorcall(R_NilValue, "Can't wait for file descriptors: out of memory.");
  }
  FdHandle *handle = args->handle;
  handle->node = node;
  args->is_r = 1;

  struct pollfd *pfd = args->fds;
  pfd = fill_pollfds(pfd, rfds, POLLIN);
  pfd = fill_pollfds(pfd, wfds, POLLOUT);
  fill_pollfds(pfd, efds, 0);

  fd_handle_incref(handle);
  R_SetExternalPtrAddr(xptr, handle);

  // `args` belongs to this thread until the wait thread exists.
  pthread_t thr;
  if (pthread_create(&thr, NULL, wait_thread, args) != 0) {
    R_ClearExternalPtr(xptr);
    fd_handle_decref(handle);
    fd_handle_release_node(handle);
    thread_args_destroy(args);
    Rf_errorcall(R_NilValue, "Thread creation failed");
  }

  UNPROTECT(4);
  return xptr;
}

// native version
//
// Can be called on any thread, so it reports every failure with its result
// and never raises an R error.
static int exec_later_fd_native(void (*func)(int *, void *), void *data, int num_fds, struct pollfd *fds, double timeout, int loop_id) {

  if (num_fds < 0)
    return 1;

  ThreadArgs *args = thread_args_create(num_fds, timeout, loop_id);
  if (args == NULL)
    return 1;
  args->native_func = func;
  args->native_data = data;
  if (num_fds)
    memcpy(args->fds, fds, (size_t) num_fds * sizeof(struct pollfd));

  pthread_t thr;
  if (pthread_create(&thr, NULL, wait_thread, args) != 0) {
    thread_args_destroy(args);
    return 1;
  }

  return 0;

}

SEXP _later_fd_cancel(SEXP xptr) {
  ASSERT_MAIN_THREAD()

  if (TYPEOF(xptr) != EXTPTRSXP || R_ExternalPtrAddr(xptr) == NULL)
    Rf_errorcall(R_NilValue, "external pointer is not valid");
  FdHandle *handle = (FdHandle *) R_ExternalPtrAddr(xptr);

  // If `active` is 1, it is changed to 0 (successful cancel), and the wait
  // thread ends when it next looks. If it is 0, the callback has run or the
  // wait was cancelled before.
  if (!fd_handle_deactivate(handle))
    return Rf_ScalarLogical(0);

  fd_handle_release_node(handle);
  return Rf_ScalarLogical(1);
}

// Schedules a C function that takes a pointer to an integer array (provided by
// this function when calling back) and a void * argument, to execute on file
// descriptor readiness. Returns 0 upon success and 1 on failure: the loop
// does not exist, memory could not be allocated, or creating the wait thread
// failed. NOTE: this is different to execLaterNative2() which returns 0 on
// failure.
int execLaterFdNative(void (*func)(int *, void *), void *data, int num_fds, struct pollfd *fds, double timeoutSecs, int loop_id) {
  ensureInitialized();
  return exec_later_fd_native(func, data, num_fds, fds, timeoutSecs, loop_id);
}
