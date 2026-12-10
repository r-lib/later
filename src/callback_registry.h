#ifndef _CALLBACK_REGISTRY_H_
#define _CALLBACK_REGISTRY_H_

#include <stddef.h>
#include <stdint.h>
#define R_NO_REMAP
#include <Rinternals.h>
#include "timestamp.h"

// ============================================================================
// Callback
// ============================================================================
//
// A Callback is plain data. It holds either a C function with its argument,
// or an R function. Callbacks are created and moved on background threads as
// well as on the main thread, so the code that stores them (the queue below)
// only copies bytes and never calls the R API. The three functions declared
// here are the exception: call them on the main thread only.
// https://github.com/r-lib/later/issues/39

typedef enum {
  CALLBACK_C_FUNC,
  CALLBACK_R_FUNC
} CallbackType;

typedef struct Callback {
  Timestamp when;
  // Breaks ties between callbacks that have the same timestamp. Ids increase
  // in order of creation and are never 0.
  uint64_t callback_id;
  CallbackType type;
  union {
    struct {
      void (*func)(void *);
      void *data;
    } c_func;
    struct {
      SEXP func; // The R function.
      SEXP node; // Its node in the precious list; NULL once released.
    } r_func;
  } payload;
} Callback;

// Runs the callback. An R function raises errors by longjmp. A C function
// goes through later_invoke_native(), which turns a C++ exception into an R
// error, so this function never lets a C++ exception through. Either way it
// can longjmp: the caller owns `cb` and must destroy it on that path too.
void callback_invoke(const Callback *cb);

// Releases the R function, if there is one. Call it exactly once for each
// callback that leaves a queue. Does not allocate, so it is safe with a mutex
// held and in an R_UnwindProtect cleanup handler.
void callback_destroy(Callback *cb);

// A named list: `id` (a double), `when` (seconds from now) and `callback`
// (the R function, or the string "C/C++ function"). Allocates.
SEXP callback_r_representation(const Callback *cb);

// Sorts `items` into the order in which they would run, then returns a list of
// their representations. Allocates. The caller keeps the R functions in
// `items` protected.
SEXP callback_list_r_representation(Callback *items, size_t n);

// The C++ shim in callback_invoke.cpp. These two functions call a native
// callback and turn any C++ exception that it throws into an R error or
// interrupt. See https://github.com/r-lib/later/issues/191 and
// https://github.com/r-lib/later/pull/241.
void later_invoke_native(void (*func)(void *), void *data);
void later_invoke_native_fd(void (*func)(int *, void *), int *results, void *data);


// ============================================================================
// CallbackRegistry
// ============================================================================
//
// A queue of callbacks for one event loop, with links to the registries of
// its parent and child loops.
//
// A registry has no lock of its own. The registry table owns every registry
// and guards all of them with one mutex (see callback_registry_table.h), so:
//
// * Call every callback_registry_*() function with the table mutex held.
// * Do not keep a CallbackRegistry pointer after the mutex is released. Any R
//   code that runs in between can remove the registry. Keep the loop id and
//   look the registry up again.
//
// Only callback_registry_table.c uses these functions. Other code uses the
// registry_table_*() functions, which take a loop id.
//
// None of these functions allocates R memory or raises an R error, so none
// can longjmp.

// A binary min-heap, ordered by (when, callback_id). items[0] is the next
// callback to run.
typedef struct {
  Callback *items;
  size_t count;
  size_t capacity;
} CallbackQueue;

struct CallbackRegistry;

typedef struct {
  struct CallbackRegistry **items; // Not owned.
  size_t count;
  size_t capacity;
} RegistryVec;

typedef struct CallbackRegistry {
  int id;
  CallbackQueue queue;
  // The number of later_fd() waits in progress for this loop.
  int fd_waits;
  // The tree of loops. A parent runs its children when it runs. Neither link
  // owns its target.
  struct CallbackRegistry *parent;
  RegistryVec children;
} CallbackRegistry;

// Returns NULL if memory could not be allocated.
CallbackRegistry *callback_registry_create(int id);

// Removes `reg` from its parent, tells its children that they no longer have
// a parent, destroys the callbacks that are still queued, and frees `reg`.
// Main thread only.
void callback_registry_destroy(CallbackRegistry *reg);

// Makes `reg` a child of `parent`. Returns 0, with nothing changed, if memory
// could not be allocated.
int callback_registry_set_parent(CallbackRegistry *reg, CallbackRegistry *parent);

// The smallest child id that is larger than `after`, or -1 if there is none.
// Give -1 to get the first child.
int callback_registry_next_child(const CallbackRegistry *reg, int after);

// The largest child id, or -1 if there are no children.
int callback_registry_last_child(const CallbackRegistry *reg);

// Adds an R function to run `secs` seconds from now. `node` is what
// later_preserve(func) returned: the caller gets it before it takes the
// mutex. Returns the callback id, or 0 if memory could not be allocated. On
// failure the caller still owns `node` and must release it.
// Main thread only.
uint64_t callback_registry_add_r(CallbackRegistry *reg, SEXP func, SEXP node, double secs);

// Adds a C function to run `secs` seconds from now. Returns the callback id,
// or 0 if memory could not be allocated. Can be called on any thread.
uint64_t callback_registry_add_c(CallbackRegistry *reg, void (*func)(void *), void *data, double secs);

// Removes and destroys the callback with this id. Returns 0 if it is not in
// the queue. Main thread only.
int callback_registry_cancel(CallbackRegistry *reg, uint64_t id);

// The earliest timestamp in the queue, and in the queues of the children if
// `recursive`. Returns 1 and writes *out if there is one. Returns 0 and leaves
// *out as it is if there is nothing queued.
int callback_registry_next_timestamp(const CallbackRegistry *reg, int recursive, Timestamp *out);

// Is there nothing queued, and no later_fd() wait in progress? Includes the
// children if `recursive`.
int callback_registry_empty(const CallbackRegistry *reg, int recursive);

// Is there a callback that is ready to run at `time`? Includes the children
// if `recursive`.
int callback_registry_due(const CallbackRegistry *reg, const Timestamp *time, int recursive);

// Moves the next callback into *out if it is ready to run at `time`. Returns
// 0 if nothing is ready. The caller owns the callback and must destroy it.
int callback_registry_pop(CallbackRegistry *reg, const Timestamp *time, Callback *out);

// The number of callbacks in the queue.
size_t callback_registry_count(const CallbackRegistry *reg);

// Copies the queue to `out`, which has space for callback_registry_count()
// callbacks, in no particular order. Stores each R function in `funcs`, a
// list of at least that length, which keeps them protected after the mutex is
// released. The queue still owns the callbacks: do not destroy the copies.
void callback_registry_copy(const CallbackRegistry *reg, Callback *out, SEXP funcs);

#endif // _CALLBACK_REGISTRY_H_
