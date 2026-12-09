#ifndef _CALLBACK_REGISTRY_TABLE_H_
#define _CALLBACK_REGISTRY_TABLE_H_

#include "callback_registry.h"

// ============================================================================
// Callback registry table
// ============================================================================
//
// The table owns the CallbackRegistry of every event loop and finds it by
// loop id. The registries also form trees. The global loop is the root of
// one. A loop that is created without a parent is the root of another.
//
// One recursive mutex guards the table and every registry in it. If each
// registry had its own lock, some operations would take locks down the tree
// and some up the tree, and two threads could deadlock.
//
// Every function here takes a loop id and looks the registry up with the
// mutex held. No function gives out a CallbackRegistry pointer, because any
// R code that runs can remove a registry: a callback, a finalizer that runs
// during an allocation, or an interrupt check. Loops are only removed on the
// main thread and R does not use an id twice, so a lookup that fails means
// that the loop is gone.
//
// The functions are thread-safe. Those marked "main thread only" call the R
// API or release R objects.
//
// No function holds the mutex while it does something that can longjmp (an
// R error, an R allocation or an interrupt check). A longjmp would skip the
// unlock, and every background thread that schedules a callback would then
// block forever.

// Call once, from R_init_later(), before any other function here. Returns 0
// on success.
int registry_table_init(void);

// Lock directly to make a sequence of operations atomic. The mutex is
// recursive. Do not run R code or do anything that can longjmp before unlocking.
void registry_table_lock(void);
void registry_table_unlock(void);

int registry_table_exists(int id);

typedef enum {
  REGISTRY_CREATE_OK,
  REGISTRY_CREATE_EXISTS,    // A loop with this id exists already.
  REGISTRY_CREATE_NO_PARENT, // The parent loop does not exist.
  REGISTRY_CREATE_NO_MEMORY
} RegistryCreateStatus;

// Creates the registry for a new loop. If `parent_id` is -1, the loop has no
// parent. The caller raises the R error if the status is not
// REGISTRY_CREATE_OK. Main thread only.
RegistryCreateStatus registry_table_create(int id, int parent_id);

// Removes a loop and destroys the callbacks that are still in its queue. Its
// children no longer have a parent. Returns 0 if the loop does not exist.
// Main thread only.
int registry_table_remove(int id);

// Call when the R loop handle that refers to a loop is destroyed. If the loop
// exists and this is the first such call for it, removes the loops that can
// now go (see registry_table_prune()) and returns 1. If not, returns 0.
// Main thread only.
int registry_table_notify_r_ref_deleted(int id);

// Removes each loop that has no R loop handle and that either is empty or has
// no parent. A loop with no parent and no handle can never run, so it does not
// have to be empty. Main thread only.
void registry_table_prune(void);

// Schedules an R function to run on a loop `secs` seconds from now. `node` is
// what later_preserve(func) returned. Returns the callback id. Returns 0 if
// the loop does not exist or memory could not be allocated: the caller still
// owns `node` and must release it. Main thread only.
uint64_t registry_table_schedule_r(int loop_id, SEXP func, SEXP node, double secs);

// Schedules a C function to run on a loop `secs` seconds from now. Returns the
// callback id, or 0 if the loop does not exist or memory could not be
// allocated. Can be called on any thread, so it never raises an R error.
uint64_t registry_table_schedule_c(int loop_id, void (*func)(void *), void *data, double secs);

// Removes a callback from the queue of a loop and destroys it. Returns 0 if
// the loop or the callback does not exist. Main thread only.
int registry_table_cancel(int loop_id, uint64_t callback_id);

// The earliest timestamp in the queue of a loop, and in the queues of its
// descendants if `recursive`. Returns 1 and writes *out if there is one.
// Returns 0 and leaves *out as it is if nothing is queued or the loop does not
// exist.
int registry_table_next_timestamp(int loop_id, int recursive, Timestamp *out);

// Returns 1 if a loop has nothing queued and no later_fd() wait in progress,
// or if it does not exist. Includes its descendants if `recursive`.
int registry_table_empty(int loop_id, int recursive);

// Moves the next callback of a loop into *out if it is ready to run at `now`.
// The caller owns the callback and must destroy it. Returns 0 if nothing is
// ready or the loop does not exist. Main thread only.
int registry_table_pop(int loop_id, const Timestamp *now, Callback *out);

// Blocks until a callback of a loop or one of its descendants is ready to
// run, or `timeout_secs` have passed. A negative or infinite timeout means no
// limit. Returns 1 if a callback is ready, and 0 if not or if the loop was
// removed during the wait.
//
// Checks for user interrupts, with the mutex released, so it can longjmp.
// Main thread only. Do not call it with the mutex held.
int registry_table_wait(int loop_id, double timeout_secs);

// To run the children of a loop, in order of id, when callbacks can add and
// remove loops at each step:
//
//   const int last = registry_table_last_child(id);
//   int child = -1;
//   while ((child = registry_table_next_child(id, child)) >= 0 && child <= last)
//     ...
//
// registry_table_next_child() returns the smallest id of a child of `id`
// that is larger than `after`. registry_table_last_child() returns the
// largest id of a child of `id`. Both return -1 if there is no such child or
// the loop `id` does not exist.
int registry_table_next_child(int id, int after);
int registry_table_last_child(int id);

// Adds `delta` to the number of later_fd() waits in progress for a loop. Returns
// 0 if the loop does not exist. Can be called on any thread.
int registry_table_fd_waits_add(int loop_id, int delta);

// The queue of a loop, as a list with one element for each callback in the
// order in which they would run. See callback_r_representation(). Returns
// R_NilValue if the loop does not exist. Allocates. Main thread only.
SEXP registry_table_list(int loop_id);

#endif // _CALLBACK_REGISTRY_TABLE_H_
