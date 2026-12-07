#ifndef _THREADUTILS_H_
#define _THREADUTILS_H_

#include <stdexcept>
#include <type_traits>

#include <errno.h>
#include <pthread.h>
#include <time.h>
#include "timeconv.h"

class ConditionVariable;

class Mutex {
  friend class ConditionVariable;
  pthread_mutex_t _m;

public:
  enum Type {
    Plain,     // a simple non-recursive mutex
    Recursive  // may be locked again by the thread that already holds it
  };

  Mutex(Type type) {
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) != 0) {
      throw std::runtime_error("Mutex creation failed");
    }
    if (type == Recursive) {
      pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    }
    int res = pthread_mutex_init(&_m, &attr);
    pthread_mutexattr_destroy(&attr);
    if (res != 0) {
      throw std::runtime_error("Mutex creation failed");
    }
  }

  // Make non-copyable
  Mutex(const Mutex&) = delete;
  Mutex& operator=(const Mutex&) = delete;

  virtual ~Mutex() {
    pthread_mutex_destroy(&_m);
  }

  void lock() {
    if (pthread_mutex_lock(&_m) != 0) {
      throw std::runtime_error("Mutex failed to lock");
    }
  }

  bool tryLock() {
    int res = pthread_mutex_trylock(&_m);
    if (res == 0) {
      return true;
    } else if (res == EBUSY) {
      return false;
    } else {
      throw std::runtime_error("Mutex failed to trylock");
    }
  }

  void unlock() {
    if (pthread_mutex_unlock(&_m) != 0) {
      throw std::runtime_error("Mutex failed to unlock");
    }
  }
};

class Guard {
  Mutex* _mutex;

public:
  Guard(Mutex* mutex) : _mutex(mutex) {
    _mutex->lock();
  }

  // Make non-copyable
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

  ~Guard() {
    _mutex->unlock();
  }
};

class ConditionVariable {
  pthread_mutex_t* _m;
  pthread_cond_t _c;

public:
  ConditionVariable(Mutex& mutex) : _m(&mutex._m) {
    // If time_t isn't integral, our addSeconds logic needs to change,
    // as it relies on casting to time_t being a truncation.
    if (!std::is_integral<time_t>::value)
      throw std::runtime_error("Integral time_t type expected");
    // If time_t isn't signed, our addSeconds logic can't handle
    // negative values for secs.
    if (!std::is_signed<time_t>::value)
      throw std::runtime_error("Signed time_t type expected");

    if (pthread_cond_init(&_c, NULL) != 0)
      throw std::runtime_error("Condition variable failed to initialize");
  }

  // Make non-copyable
  ConditionVariable(const ConditionVariable&) = delete;
  ConditionVariable& operator=(const ConditionVariable&) = delete;

  virtual ~ConditionVariable() {
    pthread_cond_destroy(&_c);
  }

  // Unblocks one thread (if any are waiting)
  void signal() {
    if (pthread_cond_signal(&_c) != 0)
      throw std::runtime_error("Condition variable failed to signal");
  }

  // Unblocks all waiting threads
  void broadcast() {
    if (pthread_cond_broadcast(&_c) != 0)
      throw std::runtime_error("Condition variable failed to broadcast");
  }

  void wait() {
    if (pthread_cond_wait(&_c, _m) != 0)
      throw std::runtime_error("Condition variable failed to wait");
  }

  // Returns true if signalled (or woken spuriously), false if the timeout
  // elapsed.
  bool timedwait(double timeoutSecs) {
    // pthread_cond_timedwait() takes an absolute time on CLOCK_REALTIME.
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
      throw std::runtime_error("clock_gettime failed");
    }

    ts = addSeconds(ts, timeoutSecs);

    int res = pthread_cond_timedwait(&_c, _m, &ts);
    if (res == 0) {
      return true;
    } else if (res == ETIMEDOUT) {
      return false;
    } else {
      throw std::runtime_error("Condition variable failed to timedwait");
    }
  }
};

#endif // _THREADUTILS_H_
