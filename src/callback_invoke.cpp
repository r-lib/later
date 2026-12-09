// The only C++ file in the package. The rest is C.
//
// Packages that link to later schedule native callbacks whose bodies are C++
// and can throw. A C++ exception that unwinds into a C frame is undefined
// behavior, and in practice it terminates R. The two functions at the end of
// this file call a native callback and catch whatever it throws, in the same
// function that makes the call, then turn it into an R error or interrupt.
// See https://github.com/r-lib/later/issues/191 and
// https://github.com/r-lib/later/pull/241.
//
// Rules for this file:
//
// * It includes no package headers. They are C headers: they have no
//   extern "C" guards, and they can use C11 features such as atomics, which
//   are not valid C++. callback_registry.h declares the two entry points for
//   the C code.
// * It compiles as C++98, which is the default for R 3.5 on Windows.
// * The entry points hold no object that has a non-trivial destructor. An R
//   longjmp passes through them (when the callback itself raises an R error,
//   and when this file raises one), and it would skip such a destructor.
// * Nothing longjmps from inside a catch block.

#include <stdio.h>
#include <exception>
#define R_NO_REMAP
#include <Rinternals.h>

// Not from interrupt.h: that header has no extern "C" guard, so it would give
// this function a C++ name.
extern "C" void Rf_onintr(void);

// Callbacks that are compiled with Rcpp throw these two types, which do not
// derive from std::exception. The first one means that an R error or
// interrupt is unwinding the stack: Rcpp caught the longjmp and holds the
// token that continues it. The second one means that the user interrupted.
//
// Rcpp is not a dependency, so its types are declared again here. A catch
// clause matches by the name of the type, so the names and the layout must
// stay the same as in Rcpp/exceptions.h and Rcpp/Interrupt.h.
namespace Rcpp {
struct LongjumpException { SEXP token; };
namespace internal { class InterruptedException {}; }
}

namespace {

enum Outcome { CPP_ERROR, R_UNWIND, R_INTERRUPT };

// Callbacks only run on the main thread. R cuts the message of an error that
// is raised from C at this length, so a shorter buffer would cut it sooner.
char msg[8192];

// Call only from inside a catch (...) block.
Outcome classify(SEXP* token) {
  try {
    throw;
  } catch (Rcpp::LongjumpException& e) {
    *token = e.token;
    return R_UNWIND;
  } catch (Rcpp::internal::InterruptedException&) {
    return R_INTERRUPT;
  } catch (std::exception& e) {
    // what() is only valid while the exception exists, so copy it.
    snprintf(msg, sizeof(msg), "%s", e.what());
  } catch (...) {
    snprintf(msg, sizeof(msg), "later: c++ exception (unknown reason) in callback");
  }
  return CPP_ERROR;
}

// Call after the catch block has ended. The exception object no longer
// exists, so the longjmp does not skip its destructor.
void forward_to_r(Outcome outcome, SEXP token) {
  if (outcome == R_UNWIND) {
    // The same steps as Rcpp::internal::resumeJump().
    if (TYPEOF(token) == VECSXP && Rf_length(token) == 1 &&
        Rf_inherits(token, "Rcpp:longjumpSentinel"))
      token = VECTOR_ELT(token, 0);
    R_ReleaseObject(token); // Rcpp preserved it before it threw.
    R_ContinueUnwind(token); // Does not return.
  }
  if (outcome == R_INTERRUPT) {
    Rf_onintr(); // Returns only if interrupts are suspended.
    return;
  }
  Rf_errorcall(R_NilValue, "%s", msg);
}

} // namespace

extern "C" void later_invoke_native(void (*func)(void*), void* data) {
  Outcome outcome;
  SEXP token = R_NilValue;
  try {
    func(data);
    return;
  } catch (...) {
    outcome = classify(&token);
  }
  forward_to_r(outcome, token);
}

extern "C" void later_invoke_native_fd(void (*func)(int*, void*), int* results, void* data) {
  Outcome outcome;
  SEXP token = R_NilValue;
  try {
    func(results, data);
    return;
  } catch (...) {
    outcome = classify(&token);
  }
  forward_to_r(outcome, token);
}
