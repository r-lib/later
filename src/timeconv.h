#ifndef _LATER_TIMECONV_H_
#define _LATER_TIMECONV_H_

#include <time.h>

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
