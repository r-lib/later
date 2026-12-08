// Included on every platform: ISO C does not allow a file with no declarations.
#include "later.h"

#ifndef _WIN32

#include <R_ext/eventloop.h>
#include <pthread.h>
#include <unistd.h>

#include "callback_registry_table.h"
#include "timer_posix.h"
#include "debug.h"

#define LATER_ACTIVITY 20
#define LATER_DUMMY_ACTIVITY 21

// Whether we have initialized the input handler.
static int initialized = 0;

// The handles to the read and write ends of a pipe. We use this pipe
// to signal R's input handler callback mechanism that we want to be
// called back.
static int pipe_in  = -1;
static int pipe_out = -1;

static int dummy_pipe_in  = -1;
static int dummy_pipe_out = -1;

// Whether the file descriptor is ready for reading, i.e., whether
// the input handler callback is scheduled to be called. We use this
// to avoid unnecessarily writing to the pipe.
static int hot = 0;
// This mutex protects reading/writing of `hot` and of reading from/writing to
// the pipe.
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

// The buffer we're using for the pipe. This doesn't have to be large,
// in theory it only ever holds zero or one byte.
static char buf[256];

// Makes the file descriptor ready for reading, or not. Setting it to ready
// (1) can be done from any thread. Setting it to not ready (0) can raise an R
// warning, so do that on the main thread only.
static void set_fd(int ready) {
  int read_failed = 0;

  pthread_mutex_lock(&m);
  if (ready != hot) {
    if (ready) {
      ssize_t cbytes = write(pipe_in, "a", 1);
      (void)cbytes; // squelch compiler warning
      hot = 1;
    } else {
      if (read(pipe_out, buf, sizeof(buf)) < 0) {
        read_failed = 1;
      }
      hot = 0;
    }
  }
  pthread_mutex_unlock(&m);

  // The warning is an R error under options(warn = 2), and an error is a
  // longjmp, which must not happen with the mutex held.
  if (read_failed) {
    Rf_warningcall_immediate(R_NilValue, "Failed to read out of pipe for later package");
  }
}

// Runs on the timer's background thread.
static void fd_on(void) {
  set_fd(1);
}

static Timer timer;
// The process that owns the timer, from later_posix_init() to
// later_posix_fini(); 0 at other times. A forked child has a copy of the
// timer, but not the timer thread.
static pid_t timer_pid = 0;

int later_posix_init(void) {
  if (timer_init(&timer, fd_on) != 0)
    return 1;
  timer_pid = getpid();
  return 0;
}

// Ends the timer thread when the process exits. R does not unload packages
// at exit, so R_unload_later() does not run, and a thread that still exists
// then is reported by valgrind as a possible leak. The mutex and the
// condition variable stay valid: a thread of another package can still
// schedule a callback during exit, which gets as far as timer_set().
//
// This also runs when the shared object is unloaded, after
// R_unload_later(), and then does nothing. A forked child must not wait for
// a thread that it does not have.
#ifdef __GNUC__
__attribute__((destructor))
static void stop_timer_at_exit(void) {
  if (timer_pid != 0 && timer_pid == getpid())
    timer_stop(&timer);
}
#endif

// Finds the next event in a registry and, if there is one, sets the timer,
// which makes the file descriptor ready when the event is due.
static void reset_timer(int loop_id) {
  Timestamp next;
  if (registry_table_next_timestamp(loop_id, 1, &next)) {
    timer_set(&timer, next);
  }
}

static void async_input_handler(void *data) {
  (void)data;
  ASSERT_MAIN_THREAD()
  set_fd(0);

  if (!at_top_level()) {
    // It's not safe to run arbitrary callbacks when other R code
    // is already running. Wait until we're back at the top level.

    // jcheng 2017-08-02: We can't just leave the file descriptor hot and let
    // async_input_handler get invoked as fast as possible. Previously we did
    // this, but on POSIX systems, it interferes with R_SocketWait.
    // https://github.com/r-lib/later/issues/4
    // Instead, we set the file descriptor to cold, and tell the timer to fire
    // again in a few milliseconds. This should give enough breathing room that
    // we don't interfere with the sockets too much.
    // shikokuchuo 2026-02-07: reduced to just one millisecond
    timer_set(&timer, timestamp_future(0.001));
    return;
  }

  // An exception (including R-level error) that occurs in a callback must not
  // reach the top level from an R input handler: R appears to be unable to
  // handle it properly. So errors and interrupts stop inside this call.
  // https://github.com/r-lib/later/issues/12
  // https://github.com/RcppCore/Rcpp/issues/753
  // https://github.com/r-lib/later/issues/31
  if (!exec_callbacks_for_top_level_swallow()) {
    DEBUG_LOG("async_input_handler: caught exception", LOG_INFO);
  }

  // jcheng 2017-08-01: While callbacks are executing, make the file descriptor
  // not-ready so that our input handler is not even called back by R.
  // Previously we'd let the input handler run but return quickly, but this
  // seemed to cause R_SocketWait to hang (encountered while working with the
  // future package, trying to call value(future) with plan(multisession)).
  //
  // So the file descriptor is still not-ready here, and the timer has to be
  // set for the next event. The call above always returns, so this runs
  // whether or not a callback raised an error.
  reset_timer(GLOBAL_LOOP);
}

static InputHandler* inputHandlerHandle;
static InputHandler* dummyInputHandlerHandle;

// If the real input handler has been removed, the dummy input handler removes
// itself. The real input handler cannot remove both; otherwise a segfault
// could occur.
static void remove_dummy_handler(void *data) {
  (void)data;
  ASSERT_MAIN_THREAD()
  removeInputHandler(&R_InputHandlers, dummyInputHandlerHandle);
  if (dummy_pipe_in  > 0) {
    close(dummy_pipe_in);
    dummy_pipe_in  = -1;
  }
  if (dummy_pipe_out > 0) {
    close(dummy_pipe_out);
    dummy_pipe_out = -1;
  }
}

// Removes both input handlers and closes their pipes.
static void remove_input_handlers(void) {
  if (initialized) {
    removeInputHandler(&R_InputHandlers, inputHandlerHandle);

    if (pipe_in  > 0) {
      close(pipe_in);
      pipe_in = -1;
    }
    if (pipe_out > 0) {
      close(pipe_out);
      pipe_out = -1;
    }

    removeInputHandler(&R_InputHandlers, dummyInputHandlerHandle);
    if (dummy_pipe_in  > 0) {
      close(dummy_pipe_in);
      dummy_pipe_in  = -1;
    }
    if (dummy_pipe_out > 0) {
      close(dummy_pipe_out);
      dummy_pipe_out = -1;
    }

    initialized = 0;
  }
}

// Callback to run in child process after forking.
static void child_proc_after_fork(void) {
  ASSERT_MAIN_THREAD()
  remove_input_handlers();
}

void later_posix_fini(void) {
  // Stop the timer thread first: it writes to the pipe.
  timer_pid = 0;
  timer_destroy(&timer);

  // R must not call the input handlers after the code of this package is
  // unloaded. If the pipe is readable at that point, because a callback is
  // due, R calls the handler the next time that it waits for input.
  remove_input_handlers();
}

void ensureAutorunnerInitialized(void) {
  if (!initialized) {
    int pipes[2];
    if (pipe(pipes)) {
      Rf_errorcall(R_NilValue, "Failed to create pipe");
    }
    pipe_out = pipes[0];
    pipe_in = pipes[1];

    inputHandlerHandle = addInputHandler(R_InputHandlers, pipe_out, async_input_handler, LATER_ACTIVITY);

   // If the R process is forked, make sure that the child process doesn't mess
   // with the pipes. This also means that functions scheduled in the child
   // process with `later()` will only work if `run_now()` is called. In this
   // situation, there's also the danger that a function will be scheduled by
   // the parent process and then will be executed in the child process (in
   // addition to in the parent process).
   // https://github.com/r-lib/later/issues/140
   pthread_atfork(NULL, NULL, child_proc_after_fork);

    // Need to add a dummy input handler to avoid segfault when the "real"
    // input handler removes the subsequent input handler in the linked list.
    // See https://github.com/rstudio/httpuv/issues/78
    int dummy_pipes[2];
    if (pipe(dummy_pipes)) {
      Rf_errorcall(R_NilValue, "Failed to create pipe");
    }
    dummy_pipe_out = dummy_pipes[0];
    dummy_pipe_in  = dummy_pipes[1];
    dummyInputHandlerHandle = addInputHandler(R_InputHandlers, dummy_pipe_out, remove_dummy_handler, LATER_DUMMY_ACTIVITY);

    initialized = 1;
  }
}

uint64_t do_exec_later_r(int loop_id, SEXP callback, SEXP node, double delaySecs, int resetTimer) {
  ASSERT_MAIN_THREAD()
  uint64_t callback_id = registry_table_schedule_r(loop_id, callback, node, delaySecs);

  // The timer needs to be reset only if we're using the global loop, because
  // this usage of the timer is relevant only when the event loop is driven by
  // R's input handler (at the idle console), and only the global loop is by
  // that.
  if (callback_id && resetTimer)
    reset_timer(loop_id);

  return callback_id;
}

uint64_t do_exec_later_c(int loop_id, void (*callback)(void*), void* data, double delaySecs, int resetTimer) {
  uint64_t callback_id = registry_table_schedule_c(loop_id, callback, data, delaySecs);

  // When this is not the main thread, the main thread can have run the
  // callback already. Then there may be no next event, and the timer stays
  // as it is.
  if (callback_id && resetTimer)
    reset_timer(loop_id);

  return callback_id;
}

#endif // ifndef _WIN32
