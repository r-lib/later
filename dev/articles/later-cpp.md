# Using later from C and C++

## Using later from C++

You can call
[`later::later`](https://later.r-lib.org/dev/reference/later.md) from
C++ code in your own packages, to cause your own C-style functions to be
called back. This is safe to call from either the main R thread or a
different thread; in both cases, your callback will be invoked from the
main R thread.

To use the C++ interface, you’ll need to:

- Add `later` to your `DESCRIPTION` file, under both `LinkingTo` and
  `Imports`
- Make sure that your `NAMESPACE` file has an `import(later)` entry. If
  your package uses roxygen2, you can do this by adding the following
  lines to any file under `R/`:

&nbsp;

    #' @import later
    NULL

- Add `#include <later_api.h>` to the top of each C++ file that uses the
  below APIs.

A package that has C code and no C++ code can use the same header. See
[The C API](#the-c-api) below.

### Executing a C function later

The [`later::later`](https://later.r-lib.org/dev/reference/later.md)
function is accessible from `later_api.h` and its prototype looks like
this:

``` cpp
void later(void (*func)(void*), void* data, double secs)
```

The first argument is a pointer to a function that takes one `void*`
argument and returns void. The second argument is a `void*` that will be
passed to the function when it’s called back. And the third argument is
the number of seconds to wait (at a minimum) before invoking. In all
cases, the function will be invoked on the R thread, when no user R code
is executing.

### Background tasks

This package also offers a higher-level C++ helper class called
`later::BackgroundTask`, to make it easier to execute tasks on a
background thread. It takes care of launching the background thread for
you, and returning control back to the R thread at a later point; you’re
responsible for providing the actual code that executes on the
background thread, as well as code that executes on the R thread before
and after the background task completes.

Its public/protected interface looks like this:

``` cpp
class BackgroundTask {

public:
  BackgroundTask();
  virtual ~BackgroundTask();

  // Start executing the task  
  void begin();

protected:
  // The task to be executed on the background thread.
  // Neither the R runtime nor any R data structures may be
  // touched from the background thread; any values that need
  // to be passed into or out of the Execute method must be
  // included as fields on the Task subclass object.
  virtual void execute() = 0;
  
  // A short task that runs on the main R thread after the
  // background task has completed. It's safe to access the
  // R runtime and R data structures from here.
  virtual void complete() = 0;
}
```

Create your own subclass, implementing a custom constructor plus the
`execute` and `complete` methods.

It’s critical that the code in your `execute` method not mutate any R
data structures, call any R code, or cause any R allocations, as it will
execute in a background thread where such operations are unsafe. You
can, however, perform such operations in the constructor (assuming you
perform construction only from the main R thread) and `complete` method.
Pass values between the constructor and methods using fields.

``` rcpp
#include <Rcpp.h>
#include <later_api.h>

class MyTask : public later::BackgroundTask {
public:
  MyTask(Rcpp::NumericVector vec) :
    inputVals(Rcpp::as<std::vector<double> >(vec)) {
  }

protected:
  void execute() {
    double sum = 0;
    for (std::vector<double>::const_iterator it = inputVals.begin();
      it != inputVals.end();
      it++) {
      
      sum += *it;
    }
    result = sum / inputVals.size();
  }
  
  void complete() {
    Rprintf("Result is %f\n", result);
  }

private:
  std::vector<double> inputVals;
  double result;
};
```

To run the task, `new` up your subclass and call `begin()`,
e.g. `(new MyTask(vec))->begin()`. There’s no need to keep track of the
pointer; the task object will delete itself when the task is complete.

``` r
// [[Rcpp::export]]
void asyncMean(Rcpp::NumericVector data) {
  (new MyTask(data))->begin();
}
```

It’s not very useful to execute tasks on background threads if you can’t
get access to the results back in R. We’ll soon be introducing a
complementary R package that provides a suitable “promise” or “future”
abstraction.

## The C API

`later_api.h` is also a C header. The C++ interface above is a thin
wrapper around a C API, which C code can call directly. The setup is the
same as for C++: add `later` to `LinkingTo` and `Imports` in your
`DESCRIPTION` file, add `import(later)` to your `NAMESPACE` file, and
add `#include <later_api.h>` to each C file that uses the API.

The C API has these functions:

``` c
void later_exec(void (*func)(void *), void *data, double secs, int loop_id);

void later_fd_exec(void (*func)(int *, void *), void *data, int num_fds,
                   struct pollfd *fds, double secs, int loop_id);

int later_background_task(void (*execute)(void *data),
                          void (*complete)(void *data), void *data);

int later_api_version_runtime(void);
```

`later_exec()` and `later_fd_exec()` do what
[`later::later()`](https://later.r-lib.org/dev/reference/later.md) and
[`later::later_fd()`](https://later.r-lib.org/dev/reference/later_fd.md)
do in C++. C has no default arguments, so you always give the event
loop: `GLOBAL_LOOP` for the global loop, or the id of a private loop.
You can also call these functions from C++.

### Initialization

The first call of `later_exec()` looks up a function in the later
package, and that lookup is only safe on the main R thread. The same
applies to `later_fd_exec()`. In C++, a static object in the header
makes these first calls when your package is loaded. C has no
equivalent, so make them yourself. A call with a `NULL` function
schedules nothing:

``` c
#include <later_api.h>

// Call this from R_init_<yourpackage>().
void my_later_init(void) {
  later_exec(NULL, NULL, 0, GLOBAL_LOOP);
  // Only if you use later_fd_exec():
  later_fd_exec(NULL, NULL, 0, NULL, 0, GLOBAL_LOOP);
}
```

If you do not, the first call that schedules a callback prints a warning
(“called in uninitialized state”). If that call is on a background
thread, it is not safe.

In C, the functions in the header are `static inline`. Each C file that
includes the header has its own copy of them, and each copy must be
initialized. The simplest arrangement is to call the later API from one
C file only, and to put the function above in that file.

### Background tasks in C

`later_background_task()` is the C equivalent of the `BackgroundTask`
class. It starts a background thread that calls `execute(data)`. When
that returns, `complete(data)` is called on the main R thread.

The same rules apply as for the class. The `execute` function must not
mutate any R data structures, call any R code, or cause any R
allocations. The `complete` function can do all of these. Use the struct
that `data` points to for the input and the result, and free it in
`complete`.

`later_background_task()` returns 0 if the task started. If it returns
another value, nothing was started and `data` is still yours to free.
Call it on the main R thread: it then initializes `later_exec()` for
you.

``` c
#include <string.h>
#include <later_api.h>

typedef struct {
  double *values;
  R_xlen_t n;
  double result;
} MeanTask;

// Runs on the background thread.
static void mean_execute(void *data) {
  MeanTask *task = (MeanTask *) data;
  double sum = 0;
  for (R_xlen_t i = 0; i < task->n; i++) {
    sum += task->values[i];
  }
  task->result = sum / task->n;
}

// Runs on the main R thread.
static void mean_complete(void *data) {
  MeanTask *task = (MeanTask *) data;
  double result = task->result;
  free(task->values);
  free(task);
  Rprintf("Result is %f\n", result);
}

SEXP async_mean(SEXP x) {
  if (TYPEOF(x) != REALSXP) {
    Rf_error("`x` must be a double vector.");
  }
  R_xlen_t n = Rf_xlength(x);

  // The background thread cannot read `x`, so copy the values.
  MeanTask *task = (MeanTask *) malloc(sizeof(MeanTask));
  double *values = (double *) malloc(sizeof(double) * (n > 0 ? n : 1));
  if (task == NULL || values == NULL) {
    free(task);
    free(values);
    Rf_error("Out of memory.");
  }
  memcpy(values, REAL(x), sizeof(double) * n);
  task->values = values;
  task->n = n;
  task->result = 0;

  if (later_background_task(mean_execute, mean_complete, task) != 0) {
    free(values);
    free(task);
    Rf_error("Could not start the background task.");
  }
  return R_NilValue;
}
```
