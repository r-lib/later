#include "debug.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#define R_NO_REMAP
#include <Rinternals.h>

// For debug.h
#if defined(DEBUG_THREAD)
pthread_t __main_thread__;
pthread_t __background_thread__;
#endif


#define ERR_PRINTF_MAX_SIZE 4096

// It's not safe to call REprintf from the background thread but we need some
// way to output error messages. R CMD check does not like it if the code uses
// the symbols stdout, stderr, and printf, so this function is a way to avoid
// those. It's equivalent to calling `fprintf(stderr, ...)`.
void err_printf(const char *fmt, ...) {
  char buf[ERR_PRINTF_MAX_SIZE];

  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);

  if (n < 0)
    return;

  // vsnprintf returns the length that the full message needs, which is more
  // than what is in buf if the message was truncated.
  if ((size_t) n >= sizeof(buf))
    n = sizeof(buf) - 1;

  if (write(STDERR_FILENO, buf, (size_t) n)) {}
  // This is here simply to avoid a warning about "ignoring return value" of
  // the write(), on some compilers. (Seen with gcc 4.4.7 on RHEL 6)
}

// Set the default log level
LogLevel log_level_ = LOG_ERROR;


// Sets the current log level and returns previous value. An empty string
// leaves the level as it is.
SEXP _later_log_level(SEXP level) {
  if (TYPEOF(level) != STRSXP || XLENGTH(level) != 1)
    Rf_errorcall(R_NilValue, "`level` must be a single string");

  const char *new_level = CHAR(STRING_ELT(level, 0));
  const LogLevel old_level = log_level_;

  if (strcmp(new_level, "") == 0) {
    // Do nothing
  } else if (strcmp(new_level, "OFF") == 0) {
    log_level_ = LOG_OFF;
  } else if (strcmp(new_level, "ERROR") == 0) {
    log_level_ = LOG_ERROR;
  } else if (strcmp(new_level, "WARN") == 0) {
    log_level_ = LOG_WARN;
  } else if (strcmp(new_level, "INFO") == 0) {
    log_level_ = LOG_INFO;
  } else if (strcmp(new_level, "DEBUG") == 0) {
    log_level_ = LOG_DEBUG;
  } else {
    Rf_errorcall(R_NilValue, "Unknown value for `level`");
  }

  const char *old_name;
  switch (old_level) {
    case LOG_OFF:   old_name = "OFF";   break;
    case LOG_ERROR: old_name = "ERROR"; break;
    case LOG_WARN:  old_name = "WARN";  break;
    case LOG_INFO:  old_name = "INFO";  break;
    case LOG_DEBUG: old_name = "DEBUG"; break;
    default:        old_name = "";      break;
  }
  return Rf_mkString(old_name);
}

// Reports whether package was compiled with UBSAN
SEXP _later_using_ubsan(void) {
#ifdef USING_UBSAN
  return Rf_ScalarLogical(1);
#else
  return Rf_ScalarLogical(0);
#endif
}
