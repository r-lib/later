#include "callback_registry_table.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "debug.h"
#include "timeconv.h"

// A registry, and whether an R loop handle refers to it.
typedef struct {
  int id;
  CallbackRegistry *registry; // Owned.
  int r_ref_exists;
} RegistryEntry;

// `entries` is sorted by id. There are few loops, and R gives out ids in
// increasing order, so a new entry almost always goes at the end.
//
// The mutex is recursive. It guards this table and every registry in it. The
// condition variable is signalled when a callback is added, to wake the main
// thread in registry_table_wait().
static struct {
  RegistryEntry *entries;
  size_t count;
  size_t capacity;
  pthread_mutex_t mutex;
  pthread_cond_t condvar;
} table;

static void table_lock(void) {
  pthread_mutex_lock(&table.mutex);
}

static void table_unlock(void) {
  pthread_mutex_unlock(&table.mutex);
}

void registry_table_lock(void) {
  table_lock();
}

void registry_table_unlock(void) {
  table_unlock();
}

// ============================================================================
// Internal functions: call them with the mutex held
// ============================================================================

// The index of the first entry whose id is not less than `id`.
static size_t table_lower_bound(int id) {
  size_t lo = 0, hi = table.count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (table.entries[mid].id < id) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

static RegistryEntry *table_find_entry(int id) {
  const size_t i = table_lower_bound(id);
  if (i < table.count && table.entries[i].id == id)
    return &table.entries[i];
  return NULL;
}

// Returns NULL if the loop does not exist. The result is only valid until the
// mutex is released.
static CallbackRegistry *table_find(int id) {
  const RegistryEntry *entry = table_find_entry(id);
  return entry == NULL ? NULL : entry->registry;
}

static void table_remove_at(size_t i) {
  CallbackRegistry *reg = table.entries[i].registry;
  table.count--;
  memmove(&table.entries[i], &table.entries[i + 1],
          (table.count - i) * sizeof(RegistryEntry));
  callback_registry_destroy(reg);
}

static RegistryCreateStatus table_create(int id, int parent_id) {
  const size_t i = table_lower_bound(id);
  if (i < table.count && table.entries[i].id == id)
    return REGISTRY_CREATE_EXISTS;

  CallbackRegistry *parent = NULL;
  if (parent_id != -1) {
    parent = table_find(parent_id);
    if (parent == NULL)
      return REGISTRY_CREATE_NO_PARENT;
  }

  if (table.count == table.capacity) {
    const size_t capacity = table.capacity ? table.capacity * 2 : 8;
    if (capacity > SIZE_MAX / sizeof(RegistryEntry))
      return REGISTRY_CREATE_NO_MEMORY;
    RegistryEntry *entries = realloc(table.entries, capacity * sizeof(RegistryEntry));
    if (entries == NULL)
      return REGISTRY_CREATE_NO_MEMORY;
    table.entries = entries;
    table.capacity = capacity;
  }

  CallbackRegistry *reg = callback_registry_create(id);
  if (reg == NULL)
    return REGISTRY_CREATE_NO_MEMORY;
  if (parent != NULL && !callback_registry_set_parent(reg, parent)) {
    callback_registry_destroy(reg);
    return REGISTRY_CREATE_NO_MEMORY;
  }

  memmove(&table.entries[i + 1], &table.entries[i],
          (table.count - i) * sizeof(RegistryEntry));
  table.entries[i].id = id;
  table.entries[i].registry = reg;
  table.entries[i].r_ref_exists = 1;
  table.count++;
  return REGISTRY_CREATE_OK;
}

static void table_prune(void) {
  // The entries are in order of id, and a child always has a larger id than
  // its parent. So if a parent is removed here, its children, which then have
  // no parent, are removed later in the same pass.
  size_t i = 0;
  while (i < table.count) {
    const RegistryEntry *entry = &table.entries[i];
    if (!entry->r_ref_exists &&
        (callback_registry_empty(entry->registry, 0) || entry->registry->parent == NULL)) {
      // The entries that follow move down by one: do not advance.
      table_remove_at(i);
    } else {
      i++;
    }
  }
}

// ============================================================================
// Initialization
// ============================================================================

int registry_table_init(void) {
  pthread_mutexattr_t attr;
  if (pthread_mutexattr_init(&attr))
    return 1;
  int res = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
  if (res == 0)
    res = pthread_mutex_init(&table.mutex, &attr);
  pthread_mutexattr_destroy(&attr);
  if (res)
    return 1;

  if (pthread_cond_init(&table.condvar, NULL)) {
    pthread_mutex_destroy(&table.mutex);
    return 1;
  }
  return 0;
}

// ============================================================================
// Loops
// ============================================================================

int registry_table_exists(int id) {
  table_lock();
  const int res = table_find_entry(id) != NULL;
  table_unlock();
  return res;
}

RegistryCreateStatus registry_table_create(int id, int parent_id) {
  ASSERT_MAIN_THREAD()
  table_lock();
  const RegistryCreateStatus status = table_create(id, parent_id);
  table_unlock();
  return status;
}

int registry_table_remove(int id) {
  ASSERT_MAIN_THREAD()
  table_lock();
  const size_t i = table_lower_bound(id);
  const int found = i < table.count && table.entries[i].id == id;
  if (found)
    table_remove_at(i);
  table_unlock();
  return found;
}

int registry_table_notify_r_ref_deleted(int id) {
  ASSERT_MAIN_THREAD()
  table_lock();
  RegistryEntry *entry = table_find_entry(id);
  const int res = entry != NULL && entry->r_ref_exists;
  if (res) {
    entry->r_ref_exists = 0;
    table_prune();
  }
  table_unlock();
  return res;
}

void registry_table_prune(void) {
  ASSERT_MAIN_THREAD()
  table_lock();
  table_prune();
  table_unlock();
}

int registry_table_next_child(int id, int after) {
  table_lock();
  const CallbackRegistry *reg = table_find(id);
  const int res = reg == NULL ? -1 : callback_registry_next_child(reg, after);
  table_unlock();
  return res;
}

int registry_table_last_child(int id) {
  table_lock();
  const CallbackRegistry *reg = table_find(id);
  const int res = reg == NULL ? -1 : callback_registry_last_child(reg);
  table_unlock();
  return res;
}

// ============================================================================
// Callbacks
// ============================================================================

uint64_t registry_table_schedule_r(int loop_id, SEXP func, SEXP node, double secs) {
  ASSERT_MAIN_THREAD()
  table_lock();
  CallbackRegistry *reg = table_find(loop_id);
  const uint64_t id = reg == NULL ? 0 : callback_registry_add_r(reg, func, node, secs);
  if (id)
    pthread_cond_signal(&table.condvar);
  table_unlock();
  return id;
}

uint64_t registry_table_schedule_c(int loop_id, void (*func)(void *), void *data, double secs) {
  table_lock();
  CallbackRegistry *reg = table_find(loop_id);
  const uint64_t id = reg == NULL ? 0 : callback_registry_add_c(reg, func, data, secs);
  if (id)
    pthread_cond_signal(&table.condvar);
  table_unlock();
  return id;
}

int registry_table_cancel(int loop_id, uint64_t callback_id) {
  ASSERT_MAIN_THREAD()
  table_lock();
  CallbackRegistry *reg = table_find(loop_id);
  const int res = reg != NULL && callback_registry_cancel(reg, callback_id);
  table_unlock();
  return res;
}

int registry_table_next_timestamp(int loop_id, int recursive, Timestamp *out) {
  table_lock();
  const CallbackRegistry *reg = table_find(loop_id);
  const int res = reg != NULL && callback_registry_next_timestamp(reg, recursive, out);
  table_unlock();
  return res;
}

int registry_table_empty(int loop_id, int recursive) {
  table_lock();
  const CallbackRegistry *reg = table_find(loop_id);
  const int res = reg == NULL || callback_registry_empty(reg, recursive);
  table_unlock();
  return res;
}

int registry_table_pop(int loop_id, const Timestamp *now, Callback *out) {
  ASSERT_MAIN_THREAD()
  table_lock();
  CallbackRegistry *reg = table_find(loop_id);
  const int res = reg != NULL && callback_registry_pop(reg, now, out);
  table_unlock();
  return res;
}

int registry_table_fd_waits_add(int loop_id, int delta) {
  table_lock();
  CallbackRegistry *reg = table_find(loop_id);
  const int found = reg != NULL;
  if (found)
    reg->fd_waits += delta;
  table_unlock();
  return found;
}

// ============================================================================
// Waiting
// ============================================================================

// Waits on the condition variable for `secs` seconds at most. Call with the
// mutex locked exactly once: a condition variable releases one level of a
// recursive mutex. The caller checks its condition again after any return,
// so the reason for the return does not matter.
static void table_timedwait(double secs) {
  // pthread_cond_timedwait() takes an absolute time on CLOCK_REALTIME.
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  ts = addSeconds(ts, secs);
  pthread_cond_timedwait(&table.condvar, &table.mutex, &ts);
}

int registry_table_wait(int loop_id, double timeout_secs) {
  ASSERT_MAIN_THREAD()
  if (timeout_secs == R_PosInf || timeout_secs < 0) {
    // "1000 years ought to be enough for anybody" --Bill Gates
    timeout_secs = 3e10;
  }
  const Timestamp expire = timestamp_future(timeout_secs);
  int due = 0;

  table_lock();
  for (;;) {
    // Look the loop up each time the mutex is taken: R code that ran during
    // the interrupt check can have removed it.
    const CallbackRegistry *reg = table_find(loop_id);
    if (reg == NULL)
      break;

    Timestamp end = expire;
    Timestamp next;
    if (callback_registry_next_timestamp(reg, 1, &next) && timestamp_less(&next, &expire))
      end = next;

    Timestamp now = timestamp_now();
    double wait_for = timestamp_diff_secs(&end, &now);
    if (wait_for <= 0) {
      now = timestamp_now();
      due = callback_registry_due(reg, &now, 1);
      break;
    }

    // Don't wait for more than 2 seconds at a time, in order to keep us at
    // least somewhat responsive to user interrupts.
    if (wait_for > 2)
      wait_for = 2;
    table_timedwait(wait_for);

    // The interrupt check can longjmp, and it can run R code. Release the
    // mutex first.
    table_unlock();
    R_CheckUserInterrupt();
    table_lock();
  }
  table_unlock();

  return due;
}

// ============================================================================
// Listing
// ============================================================================

SEXP registry_table_list(int loop_id) {
  ASSERT_MAIN_THREAD()
  const void *vmax = vmaxget();

  // Nothing can be allocated with the mutex held. So: read the length of the
  // queue, release the mutex, allocate space for a copy, then take the mutex
  // again. If the queue grew in between, allocate again.
  //
  // `funcs` holds the R functions of the copied callbacks. A callback can be
  // cancelled, and its function released, while the result is built.
  Callback *items = NULL;
  size_t capacity = 0;
  size_t n;
  SEXP funcs = R_NilValue;
  PROTECT_INDEX funcs_index;
  PROTECT_WITH_INDEX(funcs, &funcs_index);

  for (;;) {
    table_lock();
    const CallbackRegistry *reg = table_find(loop_id);
    if (reg == NULL) {
      table_unlock();
      vmaxset(vmax);
      UNPROTECT(1);
      return R_NilValue;
    }
    n = callback_registry_count(reg);
    if (n <= capacity) {
      callback_registry_copy(reg, items, funcs);
      table_unlock();
      break;
    }
    table_unlock();

    vmaxset(vmax);
    capacity = n;
    REPROTECT(funcs = Rf_allocVector(VECSXP, (R_xlen_t) capacity), funcs_index);
    items = (Callback *) R_alloc(capacity, (int) sizeof(Callback));
  }

  SEXP out = callback_list_r_representation(items, n);
  vmaxset(vmax);
  UNPROTECT(1);
  return out;
}
