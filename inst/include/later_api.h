#ifndef _later_later_api_h
#define _later_later_api_h

// The public API of the later package, for the native code of other packages.
// It has two layers:
//
// - A C API (later_exec(), later_fd_exec(), later_background_task(), ...),
//   which C and C++ code can use.
// - The C++ interface in namespace later (later::later(), later::later_fd(),
//   later::BackgroundTask), which is a thin wrapper around the C API.
//
// See the "Using later from C and C++" vignette for usage.

// ---- Platform prerequisites ------------------------------------------------
// System and R headers required by the later API.

#ifndef R_NO_REMAP
#define R_NO_REMAP
#endif

#ifndef STRICT_R_HEADERS
#define STRICT_R_HEADERS
#endif

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600 // so R <= 4.1 can find WSAPoll() on Windows
#endif
#include <winsock2.h>
#define WIN32_LEAN_AND_MEAN
// Taken from http://tolstoy.newcastle.edu.au/R/e2/devel/06/11/1242.html
// Undefine the Realloc macro, which is defined by both R and by Windows stuff
#undef Realloc
// Also need to undefine the Free macro
#undef Free
#include <windows.h>
#else // _WIN32
#include <poll.h>
#include <pthread.h>
#endif // _WIN32

#include <Rinternals.h>
#include <stdint.h>
#include <stdlib.h>

// ---- C API -----------------------------------------------------------------
// Every function of this header is defined in the header, and compiled into
// the package that includes it.
//
// In C++ they are ordinary inline functions, so each function-local static
// variable is shared by every translation unit of the including package. In C
// they are static inline: each translation unit has its own copy.

#ifdef __cplusplus
#define LATER_INLINE inline
extern "C" {
#else
#define LATER_INLINE static inline
#endif

// This is the version of the later API provided by this file. Ideally, this
// should match the version of the API provided by the later DLL that is
// installed on the user's system. However, since this file is compiled into
// other packages (like httpuv and promises), it is possible that there will
// be a mismatch. Compare it at run time with later_api_version_runtime().
#define LATER_H_API_VERSION 3
#define GLOBAL_LOOP 0

// Gets the version of the later API that's provided by the _actually installed_
// version of later. Main R thread only.
// # nocov start
// tested by cpp-version-mismatch job on CI
LATER_INLINE int later_api_version_runtime(void) {
  int (*dll_api_version)(void) = (int (*)(void)) R_GetCCallable("later", "apiVersion");
  return (*dll_api_version)();
}
// # nocov end

// ---- later_exec() ----------------------------------------------------------
// Schedule a C function to execute on the main R thread after a delay.
// Safe to call from any thread, once it is initialized: see below.

LATER_INLINE void later_exec(void (*func)(void*), void* data, double secs, int loop_id) {
  // This function works by retrieving the later::execLaterNative2 function
  // pointer using R_GetCCallable the first time it's called.
  // execLaterNative2 is designed to be safe to call from any thread, but
  // R_GetCCallable is only safe to call from R's main thread (otherwise you
  // get stack imbalance warnings or worse). Therefore, we have to ensure that
  // the first call happens on the main thread. A call with a NULL func does
  // this and schedules nothing.
  //
  // In C++, the statically initialized LaterInitializer object at the end of
  // this file makes that call. In C, nothing does: make it yourself, on the
  // main thread, in each translation unit that calls this function:
  //
  //   later_exec(NULL, NULL, 0, GLOBAL_LOOP);
  //
  // This file is named later_api.h instead of later.h because Rcpp treats
  // $PACKAGE.h files specially by including them in RcppExports.cpp, and we
  // definitely do not want the static initialization to happen there.

  // The function type for the real execLaterNative2
  typedef uint64_t (*elnfun)(void (*func)(void*), void*, double, int);
  static elnfun eln = NULL;
  if (!eln) {
    // Initialize if necessary
    if (func) {
      // We're not initialized but someone's trying to actually schedule
      // some code to be executed!
      REprintf(
        "Warning: later::execLaterNative2 called in uninitialized state.\n"
      );
    }
    eln = (elnfun)R_GetCCallable("later", "execLaterNative2");
  }

  // We didn't want to execute anything, just initialize
  if (!func) {
    return;
  }

  eln(func, data, secs, loop_id);
}

// ---- later_fd_exec() -------------------------------------------------------
// Schedule a C function with file descriptor polling. Safe to call from any
// thread, once it is initialized in the same way as later_exec():
//
//   later_fd_exec(NULL, NULL, 0, NULL, 0, GLOBAL_LOOP);
//
// Requires later >= 1.4.1 (API version 3).

// # nocov start
// tested by cpp-version-mismatch job on CI
LATER_INLINE int later_fd_version_error(void (*func)(int *, void *), void *data, int num_fds, struct pollfd *fds, double secs, int loop_id) {
  (void) func; (void) data; (void) num_fds; (void) fds; (void) secs; (void) loop_id;
  (Rf_error)("later_fd called, but installed version of the 'later' package is too old; please upgrade 'later' to 1.4.1 or above");
  return 1; // not reached
}
// # nocov end

LATER_INLINE void later_fd_exec(void (*func)(int *, void *), void *data, int num_fds, struct pollfd *fds, double secs, int loop_id) {
  // See above note for later_exec()

  // The function type for the real execLaterFdNative
  typedef int (*elfdnfun)(void (*)(int *, void *), void *, int, struct pollfd *, double, int);
  static elfdnfun elfdn = NULL;
  if (!elfdn) {
    // Initialize if necessary
    if (func) {
      // We're not initialized but someone's trying to actually schedule
      // some code to be executed!
      REprintf(
        "Warning: later::execLaterFdNative called in uninitialized state.\n"
      );
    }
    if (later_api_version_runtime() >= 3) {
      // Only later API version 3 supports execLaterFdNative
      elfdn = (elfdnfun) R_GetCCallable("later", "execLaterFdNative");
    } else {
      // The installed version is too old and doesn't offer execLaterFdNative.
      elfdn = later_fd_version_error;
    }
  }

  // We didn't want to execute anything, just initialize
  if (!func) {
    return;
  }

  elfdn(func, data, num_fds, fds, secs, loop_id);
}

// ---- later_background_task() -----------------------------------------------
// Run execute(data) on a new background thread and then complete(data) on the
// main R thread. This is the C equivalent of the C++ BackgroundTask class.
//
// execute() must not touch the R runtime or any R data structure. complete()
// may. Free what `data` points to in complete().
//
// Returns 0 on success. On failure nothing was started, and the caller still
// owns `data`.
//
// Call it on the main R thread. It can be called from another thread only if
// later_exec() is already initialized in this translation unit.

typedef struct {
  void (*execute)(void *);
  void (*complete)(void *);
  void *data;
} LaterBgTask;

LATER_INLINE void later_bg_complete_cb(void *raw) {
  LaterBgTask *task = (LaterBgTask *) raw;
  void (*complete)(void *) = task->complete;
  void *data = task->data;
  // Free the task first: complete() may raise an R error.
  free(task);
  complete(data);
}

#ifndef _WIN32
LATER_INLINE void *later_bg_thread(void *raw) {
  LaterBgTask *task = (LaterBgTask *) raw;
  task->execute(task->data);
  later_exec(later_bg_complete_cb, task, 0, GLOBAL_LOOP);
  return NULL;
}
#else
LATER_INLINE DWORD WINAPI later_bg_thread(LPVOID raw) {
  LaterBgTask *task = (LaterBgTask *) raw;
  task->execute(task->data);
  later_exec(later_bg_complete_cb, task, 0, GLOBAL_LOOP);
  return 1;
}
#endif

LATER_INLINE int later_background_task(void (*execute)(void *data), void (*complete)(void *data), void *data) {
  // The background thread calls later_exec(). Make sure that it is
  // initialized here, and not there. See the note in later_exec().
  later_exec(NULL, NULL, 0, GLOBAL_LOOP);

  LaterBgTask *task = (LaterBgTask *) malloc(sizeof(LaterBgTask));
  if (task == NULL) {
    return 1;
  }
  task->execute = execute;
  task->complete = complete;
  task->data = data;

#ifndef _WIN32
  pthread_attr_t attr;
  pthread_t t;
  int err = pthread_attr_init(&attr);
  if (err == 0) {
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    err = pthread_create(&t, &attr, later_bg_thread, task);
    pthread_attr_destroy(&attr);
  }
#else
  HANDLE hThread = CreateThread(NULL, 0, later_bg_thread, task, 0, NULL);
  int err = (hThread == NULL);
  if (hThread != NULL) {
    CloseHandle(hThread);
  }
#endif

  if (err) {
    free(task);
    return 1;
  }
  return 0;
}

#ifdef __cplusplus
} // extern "C"
#endif

// ---- C++ interface ---------------------------------------------------------
// The interface that C++ packages use: namespace later. Each function forwards
// to the C API above.

#ifdef __cplusplus

namespace later {

// Gets the version of the later API that's provided by the _actually installed_
// version of later.
inline int apiVersionRuntime() {
  return later_api_version_runtime();
}

// ---- later() ---------------------------------------------------------------
// Schedule a C function to execute on the main R thread after a delay.
// Safe to call from any thread.

inline void later(void (*func)(void*), void* data, double secs, int loop_id) {
  later_exec(func, data, secs, loop_id);
}

inline void later(void (*func)(void*), void* data, double secs) {
  later_exec(func, data, secs, GLOBAL_LOOP);
}

// ---- later_fd() ------------------------------------------------------------
// Schedule a C function with file descriptor polling. Safe to call from any
// thread. Requires later >= 1.4.1 (API version 3).

inline void later_fd(void (*func)(int *, void *), void *data, int num_fds, struct pollfd *fds, double secs, int loop_id) {
  later_fd_exec(func, data, num_fds, fds, secs, loop_id);
}

inline void later_fd(void (*func)(int *, void *), void *data, int num_fds, struct pollfd *fds, double secs) {
  later_fd_exec(func, data, num_fds, fds, secs, GLOBAL_LOOP);
}

// ---- BackgroundTask --------------------------------------------------------
// Helper class for running work on a background thread and returning results
// on the main R thread. Subclass and implement execute() and complete().

class BackgroundTask {

public:
  BackgroundTask() {}
  virtual ~BackgroundTask() {}

  // Start executing the task
  void begin() {
#ifndef _WIN32
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    pthread_create(&t, &attr, BackgroundTask::task_main, this);
    pthread_attr_destroy(&attr);
#else
    HANDLE hThread = ::CreateThread(
      NULL, 0,
      BackgroundTask::task_main_win,
      this,
      0,
      NULL
    );
    ::CloseHandle(hThread);
#endif
  }

protected:
  // The task to be executed on the background thread.
  // Neither the R runtime nor any R data structures may be
  // touched from the background thread; any values that need
  // to be passed into or out of the Execute method must be
  // included as fields on the Task subclass object.
  virtual void execute() = 0;

  // A short task that runs on the main R thread after the
  // background task has completed. It's safe to access the
  // R runtime and R data structures from here.
  virtual void complete() = 0;

private:
  static void* task_main(void* data) {
    BackgroundTask* task = reinterpret_cast<BackgroundTask*>(data);
    // TODO: Error handling
    task->execute();
    later_exec(&BackgroundTask::result_callback, task, 0, GLOBAL_LOOP);
    return NULL;
  }

#ifdef _WIN32
  static DWORD WINAPI task_main_win(LPVOID lpParameter) {
    task_main(lpParameter);
    return 1;
  }
#endif

  static void result_callback(void* data) {
    BackgroundTask* task = reinterpret_cast<BackgroundTask*>(data);
    // TODO: Error handling
    task->complete();
    delete task;
  }
};

} // namespace later

// ---- Static initialization -------------------------------------------------
// Ensures later_exec() and later_fd_exec() are initialized on the main R
// thread before any user code can call them from a background thread.

namespace {

class LaterInitializer {
public:
  LaterInitializer() {
    // See comment in later_exec() to learn why we need to do this
    // in a statically initialized object
    later_exec(NULL, NULL, 0, GLOBAL_LOOP);
    later_fd_exec(NULL, NULL, 0, NULL, 0, GLOBAL_LOOP);
  }
};

static LaterInitializer init;

} // namespace

#endif // __cplusplus

#endif
