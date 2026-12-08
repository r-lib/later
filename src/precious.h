#ifndef _LATER_PRECIOUS_H_
#define _LATER_PRECIOUS_H_

#define R_NO_REMAP
#include <Rinternals.h>

// A doubly-linked list that keeps R objects alive while native code holds
// them. Insertion and removal are O(1), where removal with R_ReleaseObject()
// is O(n).
//
// All four functions must be called on the main R thread.

// Call once, from R_init_later().
void later_precious_init(void);

// Call once, from R_unload_later().
void later_precious_fini(void);

// Protects `x` from garbage collection. Returns the node to give to
// later_release(). TAG(node) is `x`.
//
// Allocates, so it can longjmp: never call it with a mutex held.
SEXP later_preserve(SEXP x);

// Removes the protection that later_preserve() gave. Call it exactly once for
// each node, then set the stored node to NULL: a second release corrupts the
// list.
//
// Does not allocate, so it is safe with a mutex held and in an
// R_UnwindProtect cleanup handler.
void later_release(SEXP node);

#endif // _LATER_PRECIOUS_H_
