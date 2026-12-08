#ifndef _TIMER_POSIX_H_
#define _TIMER_POSIX_H_

#ifndef _WIN32

#include <pthread.h>
#include "timestamp.h"

// Calls a function on a background thread at a set time. The fields are
// private to timer_posix.c.
typedef struct {
  // Runs on the background thread, with the mutex held.
  void (*callback)(void);
  pthread_mutex_t mutex;
  pthread_cond_t cond;
  // The background thread is created on the first call to timer_set().
  // (Previously the thread was created with the timer, but address sanitized
  // (ASAN) builds of R would hang when pthread_create was called during
  // dlopen.)
  int has_bgthread;
  pthread_t bgthread;
  int has_wake_at;
  Timestamp wake_at;
  int stopped;
} Timer;

// Call once, from R_init_later(), before any other function here. Returns 0
// on success.
int timer_init(Timer *timer, void (*callback)(void));

// Stops the background thread and waits for it to end. The timer stays
// valid, but timer_set() does nothing from now on. Can be called more than
// once.
void timer_stop(Timer *timer);

// Stops the timer, then frees its mutex and condition variable. Call once,
// from R_unload_later(). Do not use the timer again.
void timer_destroy(Timer *timer);

// Schedules the timer to fire next at the specified time. If the timer is
// currently scheduled to fire, that will be overwritten with this one (the
// timer only tracks one timestamp at a time). Does nothing if the timer is
// stopped. Can be called on any thread.
void timer_set(Timer *timer, Timestamp when);

#endif // _WIN32

#endif // _TIMER_POSIX_H_
