#include "callback_registry.h"
#include <stdatomic.h>
#include <stdlib.h>
#include "debug.h"
#include "precious.h"

// Starts at 1, because the add functions return 0 to report a failure.
static _Atomic uint64_t next_callback_id = 1;

// ============================================================================
// Callback
// ============================================================================

static Callback callback_c_func(Timestamp when, void (*func)(void *), void *data) {
  Callback cb;
  cb.when = when;
  cb.callback_id = atomic_fetch_add(&next_callback_id, 1);
  cb.type = CALLBACK_C_FUNC;
  cb.payload.c_func.func = func;
  cb.payload.c_func.data = data;
  return cb;
}

static Callback callback_r_func(Timestamp when, SEXP func, SEXP node) {
  Callback cb;
  cb.when = when;
  cb.callback_id = atomic_fetch_add(&next_callback_id, 1);
  cb.type = CALLBACK_R_FUNC;
  cb.payload.r_func.func = func;
  cb.payload.r_func.node = node;
  return cb;
}

// A strict total order: the earlier time is first, then the lower id (the
// callback that was created first).
static int callback_less(const Callback *a, const Callback *b) {
  if (timestamp_less(&a->when, &b->when)) return 1;
  if (timestamp_less(&b->when, &a->when)) return 0;
  return a->callback_id < b->callback_id;
}

// For qsort().
static int callback_compare(const void *a, const void *b) {
  if (callback_less((const Callback *) a, (const Callback *) b)) return -1;
  if (callback_less((const Callback *) b, (const Callback *) a)) return 1;
  return 0;
}

void callback_invoke(const Callback *cb) {
  ASSERT_MAIN_THREAD()
  switch (cb->type) {
  case CALLBACK_C_FUNC:
    later_invoke_native(cb->payload.c_func.func, cb->payload.c_func.data);
    break;
  case CALLBACK_R_FUNC: {
    SEXP call = PROTECT(Rf_lang1(cb->payload.r_func.func));
    Rf_eval(call, R_GlobalEnv);
    UNPROTECT(1);
    break;
  }
  }
}

void callback_destroy(Callback *cb) {
  if (cb->type == CALLBACK_R_FUNC && cb->payload.r_func.node != NULL) {
    ASSERT_MAIN_THREAD()
    later_release(cb->payload.r_func.node);
    cb->payload.r_func.node = NULL;
  }
}

SEXP callback_r_representation(const Callback *cb) {
  ASSERT_MAIN_THREAD()
  static const char *names[] = {"id", "when", "callback", ""};
  const Timestamp now = timestamp_now();

  SEXP out = PROTECT(Rf_mkNamed(VECSXP, names));
  // R has no 64-bit integer type.
  SET_VECTOR_ELT(out, 0, Rf_ScalarReal((double) cb->callback_id));
  SET_VECTOR_ELT(out, 1, Rf_ScalarReal(timestamp_diff_secs(&cb->when, &now)));
  if (cb->type == CALLBACK_R_FUNC) {
    SET_VECTOR_ELT(out, 2, cb->payload.r_func.func);
  } else {
    SET_VECTOR_ELT(out, 2, Rf_mkString("C/C++ function"));
  }
  UNPROTECT(1);
  return out;
}

SEXP callback_list_r_representation(Callback *items, size_t n) {
  ASSERT_MAIN_THREAD()
  if (n > 1)
    qsort(items, n, sizeof(Callback), callback_compare);

  SEXP out = PROTECT(Rf_allocVector(VECSXP, (R_xlen_t) n));
  for (size_t i = 0; i < n; i++) {
    SET_VECTOR_ELT(out, (R_xlen_t) i, callback_r_representation(&items[i]));
  }
  UNPROTECT(1);
  return out;
}


// ============================================================================
// CallbackQueue
// ============================================================================
//
// These functions only copy bytes. They can run on a background thread.

// A queue that is empty and has more than this capacity gives its memory back.
#define QUEUE_KEEP_CAPACITY 1024

static void sift_up(CallbackQueue *q, size_t i) {
  const Callback cb = q->items[i];
  while (i > 0) {
    const size_t parent = (i - 1) / 2;
    if (!callback_less(&cb, &q->items[parent])) break;
    q->items[i] = q->items[parent];
    i = parent;
  }
  q->items[i] = cb;
}

static void sift_down(CallbackQueue *q, size_t i) {
  const Callback cb = q->items[i];
  for (;;) {
    size_t child = 2 * i + 1;
    if (child >= q->count) break;
    if (child + 1 < q->count &&
        callback_less(&q->items[child + 1], &q->items[child]))
      child++;
    if (!callback_less(&q->items[child], &cb)) break;
    q->items[i] = q->items[child];
    i = child;
  }
  q->items[i] = cb;
}

// Returns 0, with the queue unchanged, if memory could not be allocated.
static int queue_push(CallbackQueue *q, const Callback *cb) {
  if (q->count == q->capacity) {
    const size_t capacity = q->capacity ? q->capacity * 2 : 16;
    if (capacity > SIZE_MAX / sizeof(Callback)) return 0;
    Callback *items = realloc(q->items, capacity * sizeof(Callback));
    if (items == NULL) return 0;
    q->items = items;
    q->capacity = capacity;
  }
  q->items[q->count] = *cb;
  q->count++;
  sift_up(q, q->count - 1);
  return 1;
}

// Moves items[i] into *out. The caller has checked that i < q->count.
static void queue_remove_at(CallbackQueue *q, size_t i, Callback *out) {
  *out = q->items[i];
  q->count--;
  if (i < q->count) {
    q->items[i] = q->items[q->count];
    // The callback that moved in can belong above or below position i.
    if (i > 0 && callback_less(&q->items[i], &q->items[(i - 1) / 2])) {
      sift_up(q, i);
    } else {
      sift_down(q, i);
    }
  }
  if (q->count == 0 && q->capacity > QUEUE_KEEP_CAPACITY) {
    free(q->items);
    q->items = NULL;
    q->capacity = 0;
  }
}


// ============================================================================
// CallbackRegistry
// ============================================================================

CallbackRegistry *callback_registry_create(int id) {
  ASSERT_MAIN_THREAD()
  CallbackRegistry *reg = calloc(1, sizeof(CallbackRegistry));
  if (reg == NULL) return NULL;
  reg->id = id;
  return reg;
}

void callback_registry_destroy(CallbackRegistry *reg) {
  ASSERT_MAIN_THREAD()

  CallbackRegistry *parent = reg->parent;
  if (parent != NULL) {
    RegistryVec *siblings = &parent->children;
    for (size_t i = 0; i < siblings->count; i++) {
      if (siblings->items[i] == reg) {
        siblings->count--;
        for (; i < siblings->count; i++) {
          siblings->items[i] = siblings->items[i + 1];
        }
        break;
      }
    }
  }

  for (size_t i = 0; i < reg->children.count; i++) {
    reg->children.items[i]->parent = NULL;
  }

  for (size_t i = 0; i < reg->queue.count; i++) {
    callback_destroy(&reg->queue.items[i]);
  }

  free(reg->children.items);
  free(reg->queue.items);
  free(reg);
}

int callback_registry_set_parent(CallbackRegistry *reg, CallbackRegistry *parent) {
  ASSERT_MAIN_THREAD()
  RegistryVec *v = &parent->children;
  if (v->count == v->capacity) {
    const size_t capacity = v->capacity ? v->capacity * 2 : 4;
    if (capacity > SIZE_MAX / sizeof(CallbackRegistry *)) return 0;
    CallbackRegistry **items = realloc(v->items, capacity * sizeof(CallbackRegistry *));
    if (items == NULL) return 0;
    v->items = items;
    v->capacity = capacity;
  }
  v->items[v->count++] = reg;
  reg->parent = parent;
  return 1;
}

// Loop ids are not negative, so -1 can stand for "no child". These two
// functions do not depend on the order of `children`.
int callback_registry_next_child(const CallbackRegistry *reg, int after) {
  int next = -1;
  for (size_t i = 0; i < reg->children.count; i++) {
    const int id = reg->children.items[i]->id;
    if (id > after && (next == -1 || id < next))
      next = id;
  }
  return next;
}

int callback_registry_last_child(const CallbackRegistry *reg) {
  int last = -1;
  for (size_t i = 0; i < reg->children.count; i++) {
    const int id = reg->children.items[i]->id;
    if (id > last)
      last = id;
  }
  return last;
}

uint64_t callback_registry_add_r(CallbackRegistry *reg, SEXP func, SEXP node, double secs) {
  ASSERT_MAIN_THREAD()
  const Callback cb = callback_r_func(timestamp_future(secs), func, node);
  return queue_push(&reg->queue, &cb) ? cb.callback_id : 0;
}

uint64_t callback_registry_add_c(CallbackRegistry *reg, void (*func)(void *), void *data, double secs) {
  const Callback cb = callback_c_func(timestamp_future(secs), func, data);
  return queue_push(&reg->queue, &cb) ? cb.callback_id : 0;
}

int callback_registry_cancel(CallbackRegistry *reg, uint64_t id) {
  ASSERT_MAIN_THREAD()
  CallbackQueue *q = &reg->queue;
  for (size_t i = 0; i < q->count; i++) {
    if (q->items[i].callback_id == id) {
      Callback cb;
      queue_remove_at(q, i, &cb);
      callback_destroy(&cb);
      return 1;
    }
  }
  return 0;
}

int callback_registry_next_timestamp(const CallbackRegistry *reg, int recursive, Timestamp *out) {
  int found = 0;
  if (reg->queue.count > 0) {
    *out = reg->queue.items[0].when;
    found = 1;
  }

  if (recursive) {
    for (size_t i = 0; i < reg->children.count; i++) {
      Timestamp child;
      if (callback_registry_next_timestamp(reg->children.items[i], 1, &child) &&
          (!found || timestamp_less(&child, out))) {
        *out = child;
        found = 1;
      }
    }
  }

  return found;
}

int callback_registry_empty(const CallbackRegistry *reg, int recursive) {
  if (reg->fd_waits > 0 || reg->queue.count > 0)
    return 0;

  if (recursive) {
    for (size_t i = 0; i < reg->children.count; i++) {
      if (!callback_registry_empty(reg->children.items[i], 1))
        return 0;
    }
  }

  return 1;
}

int callback_registry_due(const CallbackRegistry *reg, const Timestamp *time, int recursive) {
  if (reg->queue.count > 0 && !timestamp_greater(&reg->queue.items[0].when, time))
    return 1;

  if (recursive) {
    for (size_t i = 0; i < reg->children.count; i++) {
      if (callback_registry_due(reg->children.items[i], time, 1))
        return 1;
    }
  }

  return 0;
}

int callback_registry_pop(CallbackRegistry *reg, const Timestamp *time, Callback *out) {
  ASSERT_MAIN_THREAD()
  if (!callback_registry_due(reg, time, 0))
    return 0;
  queue_remove_at(&reg->queue, 0, out);
  return 1;
}

size_t callback_registry_count(const CallbackRegistry *reg) {
  return reg->queue.count;
}

void callback_registry_copy(const CallbackRegistry *reg, Callback *out, SEXP funcs) {
  ASSERT_MAIN_THREAD()
  for (size_t i = 0; i < reg->queue.count; i++) {
    out[i] = reg->queue.items[i];
    if (out[i].type == CALLBACK_R_FUNC)
      SET_VECTOR_ELT(funcs, (R_xlen_t) i, out[i].payload.r_func.func);
  }
}


// ============================================================================
// Tests
// ============================================================================

// Checks that callbacks with the same timestamp run in the order in which
// they were created: first the comparison, then the queue that is built on it.
SEXP _later_testCallbackOrdering(void) {
  enum { N = 100 };
  Callback callbacks[N];
  const Timestamp ts = timestamp_now();
  for (size_t i = 0; i < N; i++) {
    callbacks[i] = callback_c_func(ts, NULL, NULL);
  }

  for (size_t i = 1; i < N; i++) {
    if (callback_less(&callbacks[i], &callbacks[i - 1]))
      Rf_errorcall(R_NilValue, "Callback ordering is broken [1]");
    if (!callback_less(&callbacks[i - 1], &callbacks[i]))
      Rf_errorcall(R_NilValue, "Callback ordering is broken [2]");
  }

  // Add the callbacks out of order (37 has no factor in common with 100, so
  // this visits each one once). Remove one from the middle of the heap, then
  // take the rest: they must come out in order of creation.
  const char *broken = NULL;
  CallbackQueue q = {NULL, 0, 0};
  Callback cb;
  for (size_t i = 0; i < N && broken == NULL; i++) {
    if (!queue_push(&q, &callbacks[(i * 37) % N]))
      broken = "Callback ordering test could not allocate memory";
  }
  if (broken == NULL) {
    queue_remove_at(&q, N / 2, &cb);
    const uint64_t removed = cb.callback_id;
    uint64_t previous = 0;
    size_t n = 0;
    while (q.count > 0) {
      queue_remove_at(&q, 0, &cb);
      if (cb.callback_id <= previous || cb.callback_id == removed)
        broken = "Callback ordering is broken [3]";
      previous = cb.callback_id;
      n++;
    }
    if (n != N - 1)
      broken = "Callback ordering is broken [4]";
  }
  free(q.items);

  if (broken != NULL)
    Rf_errorcall(R_NilValue, "%s", broken);

  return R_NilValue;
}
