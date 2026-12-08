// Included on every platform: ISO C does not allow a file with no declarations.
#include "timestamp.h"

#ifndef _WIN32

#include "timer_posix.h"
#include <time.h>
#include "timeconv.h"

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
  pthread_mutex_unlock(&timer->mutex);

  return NULL;
}

int timer_init(Timer *timer, void (*callback)(void)) {
  timer->callback = callback;
  timer->has_bgthread = 0;
  timer->has_wake_at = 0;
  timer->stopped = 0;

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

void timer_stop(Timer *timer) {
  pthread_mutex_lock(&timer->mutex);
  const int has_bgthread = timer->has_bgthread;
  timer->has_bgthread = 0;
  timer->stopped = 1;
  pthread_cond_signal(&timer->cond);
  pthread_mutex_unlock(&timer->mutex);

  // The thread needs the mutex to end, so join it with the mutex released.
  if (has_bgthread) {
    pthread_join(timer->bgthread, NULL);
  }
}

void timer_destroy(Timer *timer) {
  // Must stop background thread before cleaning up condition variable and
  // mutex. Calling pthread_cond_destroy on a condvar that's being waited
  // on results in undefined behavior--on Fedora 25+ it hangs.
  timer_stop(timer);
  pthread_cond_destroy(&timer->cond);
  pthread_mutex_destroy(&timer->mutex);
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
    if (pthread_create(&timer->bgthread, NULL, timer_bg_main, timer) == 0) {
      timer->has_bgthread = 1;
    }
  }

  timer->wake_at = when;
  timer->has_wake_at = 1;
  pthread_cond_signal(&timer->cond);

  pthread_mutex_unlock(&timer->mutex);
}

#endif // _WIN32
