// Included on every platform: ISO C does not allow a file with no declarations.
#include "timestamp.h"

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

Timestamp timestamp_now(void) {
  LARGE_INTEGER count;
  QueryPerformanceCounter(&count);
  Timestamp ts;
  ts.perf_count = (int64_t) count.QuadPart;
  return ts;
}

Timestamp timestamp_future(double secs) {
  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  Timestamp ts = timestamp_now();
  ts.perf_count += (int64_t) (secs * (double) freq.QuadPart);
  return ts;
}

int timestamp_less(const Timestamp *a, const Timestamp *b) {
  return a->perf_count < b->perf_count;
}

int timestamp_greater(const Timestamp *a, const Timestamp *b) {
  return a->perf_count > b->perf_count;
}

double timestamp_diff_secs(const Timestamp *a, const Timestamp *b) {
  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  return (double) (a->perf_count - b->perf_count) / (double) freq.QuadPart;
}

#endif // _WIN32
