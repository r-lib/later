// Included on every platform: ISO C does not allow a file with no declarations.
#include "timestamp.h"

#ifndef _WIN32

#include "timer_posix.h"
#include <signal.h>
#include <time.h>
#include "timeconv.h"

// The longest that timer_stop() waits for the background thread, in seconds.
#define TIMER_STOP_TIMEOUT_SECS 1.0

static void *timer_bg_main(void *data) {
  Timer *timer = (Timer *) data;

  pthread_mutex_lock(&timer->mutex);
  for (;;) {
    // Guarded wait; we can't pass here until either the timer is stopped or we
    // have a wait time.
    while (!(timer->stopped || timer->has_wake_at)) {
      pthread_cond_wait(&timer->cond, &timer->mutex);
    }

    // We're stopped; leave the loop, which ends the thread.
    if (timer->stopped) {
      break;
    }

    // The wake time has been set. If it is in the future, wait for it, then
    // start the loop again. The wait ends when the time elapses, and also when
    // the timer is stopped or given another wake time. The top of the loop
    // finds out which.
    const Timestamp now = timestamp_now();
    const double secs = timestamp_diff_secs(&timer->wake_at, &now);
    if (secs > 0) {
      // pthread_cond_timedwait() takes an absolute time on CLOCK_REALTIME.
      struct timespec ts;
      clock_gettime(CLOCK_REALTIME, &ts);
      ts = addSeconds(ts, secs);
      pthread_cond_timedwait(&timer->cond, &timer->mutex, &ts);
      continue;
    }

    // The wake time has passed. Go ahead and execute now.
    timer->has_wake_at = 0;
    timer->callback();
  }
  // timer_stop() joins this thread once `finished` is set, so no signal
  // handler may run from here on: block all signals again.
  sigset_t all;
  sigfillset(&all);
  pthread_sigmask(SIG_SETMASK, &all, NULL);
  atomic_store(&timer->finished, 1);
  pthread_mutex_unlock(&timer->mutex);

  return NULL;
}

int timer_init(Timer *timer, void (*callback)(void)) {
  timer->callback = callback;
  timer->has_bgthread = 0;
  timer->has_wake_at = 0;
  timer->stopped = 0;
  atomic_init(&timer->finished, 0);

  pthread_mutexattr_t attr;
  if (pthread_mutexattr_init(&attr))
    return 1;
  int res = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
  if (res == 0)
    res = pthread_mutex_init(&timer->mutex, &attr);
  pthread_mutexattr_destroy(&attr);
  if (res)
    return 1;

  if (pthread_cond_init(&timer->cond, NULL)) {
    pthread_mutex_destroy(&timer->mutex);
    return 1;
  }
  return 0;
}

// Sleeps briefly and returns 1, or returns 0 if the deadline has passed.
static int sleep_before(const Timestamp *deadline) {
  const Timestamp now = timestamp_now();
  if (timestamp_diff_secs(deadline, &now) <= 0) {
    return 0;
  }
  const struct timespec ts = {0, 100000}; // 0.1 ms
  nanosleep(&ts, NULL);
  return 1;
}

// Runs at process exit, so it must always return. But a signal handler of R
// that runs on the background thread may never return (#271), and on macOS
// the thread can lose its signal mask: sigprocmask() applies to every thread.
// So no step waits without a time limit: no pthread_mutex_lock(), and no wait
// on the condition variable, which locks the mutex again.
//
// The hang was reproduced, and the fix confirmed, on macOS with the scripts
// in #271.
void timer_stop(Timer *timer) {
  const Timestamp deadline = timestamp_future(TIMER_STOP_TIMEOUT_SECS);

  while (pthread_mutex_trylock(&timer->mutex) != 0) {
    if (!sleep_before(&deadline)) {
      // The thread is stuck with the mutex held.
      return;
    }
  }
  const int has_bgthread = timer->has_bgthread;
  timer->has_bgthread = 0;
  timer->stopped = 1;
  pthread_cond_signal(&timer->cond);
  pthread_mutex_unlock(&timer->mutex);

  if (!has_bgthread) {
    return;
  }

  // The thread needs the mutex to end, so wait with it released.
  while (!atomic_load(&timer->finished)) {
    if (!sleep_before(&deadline)) {
      // The thread is stuck: leave it, so that R can exit. After an unload,
      // R crashes if it ever runs again.
      pthread_detach(timer->bgthread);
      return;
    }
  }
  pthread_join(timer->bgthread, NULL);
}

void timer_set(Timer *timer, Timestamp when) {
  pthread_mutex_lock(&timer->mutex);

  // A stopped timer never fires again, and gets no new thread.
  if (timer->stopped) {
    pthread_mutex_unlock(&timer->mutex);
    return;
  }

  // If the thread has not yet been created, create it. If that fails, the
  // next call tries again.
  if (!timer->has_bgthread) {
    // The thread inherits this mask, which keeps R's signal handlers off it
    // (#271).
    sigset_t all, old;
    sigfillset(&all);
    if (pthread_sigmask(SIG_SETMASK, &all, &old) == 0) {
      if (pthread_create(&timer->bgthread, NULL, timer_bg_main, timer) == 0) {
        timer->has_bgthread = 1;
      }
      pthread_sigmask(SIG_SETMASK, &old, NULL);
    }
  }

  timer->wake_at = when;
  timer->has_wake_at = 1;
  pthread_cond_signal(&timer->cond);

  pthread_mutex_unlock(&timer->mutex);
}

#endif // _WIN32
