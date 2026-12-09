#ifndef DEBUG_H
#define DEBUG_H

// See the Makevars file to see how to compile with various debugging settings.

#if defined(DEBUG_THREAD)
#include <assert.h>
#include <pthread.h>

extern pthread_t __main_thread__;
extern pthread_t __background_thread__;

// This must be called from the main thread so that thread assertions can be
// tested later.
#define REGISTER_MAIN_THREAD()       __main_thread__ = pthread_self();
#define REGISTER_BACKGROUND_THREAD() __background_thread__ = pthread_self();
#define ASSERT_MAIN_THREAD()         assert(pthread_equal(pthread_self(), __main_thread__));
#define ASSERT_BACKGROUND_THREAD()   assert(pthread_equal(pthread_self(), __background_thread__));

#else
#define REGISTER_MAIN_THREAD()
#define REGISTER_BACKGROUND_THREAD()
#define ASSERT_MAIN_THREAD()
#define ASSERT_BACKGROUND_THREAD()

#endif // defined(DEBUG_THREAD)


// ============================================================================
// Logging
// ============================================================================

void err_printf(const char *fmt, ...);

typedef enum {
  LOG_OFF,
  LOG_ERROR,
  LOG_WARN,
  LOG_INFO,
  LOG_DEBUG
} LogLevel;

extern LogLevel log_level_;

// This is a macro instead of a function, so that if msg is an expression that
// involves building a string, the expression is not evaluated when the message
// is not being logged.
//
// msg is a `const char *`.
#define DEBUG_LOG(msg, level) \
  do { if (log_level_ >= (level)) err_printf("%s\n", (msg)); } while (0)

#endif
