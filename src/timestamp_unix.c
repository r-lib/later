// Included on every platform: ISO C does not allow a file with no declarations.
#include "timestamp.h"

#ifndef _WIN32

#include "timeconv.h"

Timestamp timestamp_now(void) {
  Timestamp ts;
  // CLOCK_MONOTONIC ensures that we never get timestamps that go backward in
  // time due to clock adjustment. https://github.com/r-lib/later/issues/150
  clock_gettime(CLOCK_MONOTONIC, &ts.time);
  return ts;
}

Timestamp timestamp_future(double secs) {
  Timestamp ts = timestamp_now();
  ts.time = addSeconds(ts.time, secs);
  return ts;
}

int timestamp_less(const Timestamp *a, const Timestamp *b) {
  return a->time.tv_sec < b->time.tv_sec ||
    (a->time.tv_sec == b->time.tv_sec && a->time.tv_nsec < b->time.tv_nsec);
}

int timestamp_greater(const Timestamp *a, const Timestamp *b) {
  return a->time.tv_sec > b->time.tv_sec ||
    (a->time.tv_sec == b->time.tv_sec && a->time.tv_nsec > b->time.tv_nsec);
}

double timestamp_diff_secs(const Timestamp *a, const Timestamp *b) {
  double sec_diff = (double) (a->time.tv_sec - b->time.tv_sec);
  sec_diff += (double) (a->time.tv_nsec - b->time.tv_nsec) / 1.0e9;
  return sec_diff;
}

#endif // _WIN32
