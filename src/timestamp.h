#ifndef _TIMESTAMP_H_
#define _TIMESTAMP_H_

#ifdef _WIN32
#include <stdint.h>
#else
#include <time.h>
#endif

// A point in time on a monotonic clock. Plain data: copy it by value.
typedef struct {
#ifdef _WIN32
  // QueryPerformanceCounter value. An int64_t and not a LARGE_INTEGER, so that
  // this header does not have to include <windows.h>.
  int64_t perf_count;
#else
  // CLOCK_MONOTONIC value.
  struct timespec time;
#endif
} Timestamp;

// The current time.
Timestamp timestamp_now(void);

// The time `secs` seconds from now. `secs` can be negative.
Timestamp timestamp_future(double secs);

// Is `a` earlier than `b`?
int timestamp_less(const Timestamp *a, const Timestamp *b);

// Is `a` later than `b`?
int timestamp_greater(const Timestamp *a, const Timestamp *b);

// The number of seconds from `b` to `a`. Positive if `a` is later than `b`.
double timestamp_diff_secs(const Timestamp *a, const Timestamp *b);

#endif // _TIMESTAMP_H_
