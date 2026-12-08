#ifndef _LATER_TIMECONV_H_
#define _LATER_TIMECONV_H_

#include <time.h>

// addSeconds() relies on a cast to time_t being a truncation, and on time_t
// holding negative values, for a negative `secs`.
_Static_assert((time_t) 0.5 == 0, "Integral time_t type expected");
_Static_assert((time_t) -1 < 0, "Signed time_t type expected");

static inline struct timespec addSeconds(struct timespec time, double secs) {
  struct timespec ts = time;
  ts.tv_sec += (time_t)secs;
  ts.tv_nsec += (secs - (time_t)secs) * 1e9L;
  if (ts.tv_nsec < 0) {
    ts.tv_nsec += 1e9L;
    ts.tv_sec--;
  }
  if (ts.tv_nsec >= 1e9L) {
    ts.tv_nsec -= 1e9L;
    ts.tv_sec++;
  }
  return ts;
}

#endif // _LATER_TIMECONV_H_
