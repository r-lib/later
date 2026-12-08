#include "precious.h"

// The list is made of cons cells: CAR is the previous node, CDR is the next
// node and TAG is the protected object. The sentinel is the head of the list
// and is the only node that R_PreserveObject() protects. Each other node is
// reachable from the sentinel through the CDR links.
static SEXP later_precious = NULL;

void later_precious_init(void) {
  later_precious = Rf_cons(R_NilValue, R_NilValue);
  R_PreserveObject(later_precious);
}

void later_precious_fini(void) {
  R_ReleaseObject(later_precious);
  later_precious = NULL;
}

SEXP later_preserve(SEXP x) {
  PROTECT(x);
  SEXP tail = CDR(later_precious);
  SEXP node = Rf_cons(later_precious, tail);
  SETCDR(later_precious, node);
  if (tail != R_NilValue)
    SETCAR(tail, node);
  SET_TAG(node, x);
  UNPROTECT(1);
  return node;
}

void later_release(SEXP node) {
  SET_TAG(node, R_NilValue);
  SEXP head = CAR(node);
  SEXP tail = CDR(node);
  SETCDR(head, tail);
  if (tail != R_NilValue)
    SETCAR(tail, head);
}
