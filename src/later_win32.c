// Included on every platform: ISO C does not allow a file with no declarations.
#include "later.h"

#ifdef _WIN32

#include "callback_registry_table.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

// Whether we have initialized the message-only window.
static int initialized = 0;

// The handle to the message-only window
static HWND hwnd;

// The ID of the timer
#define TIMER_ID 1

// The window message we use to run SetTimer on the main thread
#define WM_SETUPTIMER (WM_USER + 101)

static void setupTimer(void) {
  if (!SetTimer(hwnd, TIMER_ID, USER_TIMER_MINIMUM, NULL)) {
    Rf_error("Failed to schedule callback timer");
  }
}

static int executeHandlers(void) {
  if (!at_top_level()) {
    // It's not safe to run arbitrary callbacks when other R code
    // is already running. Wait until we're back at the top level.
    return 0;
  }

  // An exception (including R-level error) that occurs in a callback must not
  // reach the top level from a window procedure: R appears to be unable to
  // handle it properly. So errors and interrupts stop inside this call.
  // https://github.com/r-lib/later/issues/12
  // https://github.com/RcppCore/Rcpp/issues/753
  // https://github.com/r-lib/later/issues/31
  exec_callbacks_for_top_level_swallow();

  // This does not raise an error if the global loop does not exist: nothing
  // may raise an error in a window procedure.
  return registry_table_empty(GLOBAL_LOOP, 1);
}

static LRESULT CALLBACK callbackWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
  case WM_TIMER:
    if (executeHandlers()) {
      KillTimer(hwnd, TIMER_ID);
    }
    break;
  case WM_SETUPTIMER:
    setupTimer();
    break;
  default:
    return DefWindowProc(hWnd, message, wParam, lParam);
  }
  return 0;
}

void ensureAutorunnerInitialized(void) {
  if (!initialized) {
    static const char* class_name = "R_LATER_WINDOW_CLASS";
    WNDCLASSEX wc = {0};
    wc.cbSize = sizeof(WNDCLASSEX);
    wc.lpfnWndProc = callbackWndProc;
    wc.hInstance = NULL;
    wc.lpszClassName = class_name;
    if (!RegisterClassEx(&wc)) {
      Rf_errorcall(R_NilValue, "Failed to register window class");
    }

    hwnd = CreateWindowEx(0, class_name, "dummy_name", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    if (!hwnd) {
      Rf_errorcall(R_NilValue, "Failed to create message-only window");
    }

    initialized = 1;
  }
}

uint64_t do_exec_later_r(int loop_id, SEXP callback, SEXP node, double delaySecs, int resetTimer) {
  uint64_t callback_id = registry_table_schedule_r(loop_id, callback, node, delaySecs);

  if (callback_id && resetTimer)
    setupTimer();

  return callback_id;
}

uint64_t do_exec_later_c(int loop_id, void (*callback)(void*), void* data, double delaySecs, int resetTimer) {
  uint64_t callback_id = registry_table_schedule_c(loop_id, callback, data, delaySecs);

  if (callback_id && resetTimer) {
    if (GetCurrentThreadId() == GetWindowThreadProcessId(hwnd, NULL)) {
      setupTimer();
    } else {
      // Not safe to setup the timer from this thread. Instead, send a
      // message to the main thread that the timer should be set up.
      PostMessage(hwnd, WM_SETUPTIMER, 0, 0);
    }
  }

  return callback_id;
}

#endif // ifdef _WIN32
