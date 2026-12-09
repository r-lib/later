jitter <- 0.017 * 2 # Compensate for imprecision in system timer

test_that("run_now waits and returns FALSE if no tasks", {
  x <- system.time({
    result <- run_now(0.5)
  })
  expect_gte(as.numeric(x[["elapsed"]]), 0.5 - jitter)
  expect_identical(result, FALSE)

  x <- system.time({
    result <- run_now(3)
  })
  expect_gte(as.numeric(x[["elapsed"]]), 3 - jitter)
  expect_identical(result, FALSE)
})

test_that("run_now returns immediately after executing a task", {
  x <- system.time({
    later(~ {}, 0)
    result <- run_now(2)
  })
  expect_lt(as.numeric(x[["elapsed"]]), 0.25)
  expect_identical(result, TRUE)
})

test_that("run_now executes all scheduled tasks, not just one", {
  later(~ {}, 0)
  later(~ {}, 0)
  result1 <- run_now()
  result2 <- run_now()
  expect_identical(result1, TRUE)
  expect_identical(result2, FALSE)
})

test_that("run_now executes just one scheduled task, if requested", {
  result1 <- run_now()
  expect_identical(result1, FALSE)

  later(~ {}, 0)
  later(~ {}, 0)

  result2 <- run_now(all = FALSE)
  expect_identical(result2, TRUE)

  result3 <- run_now(all = FALSE)
  expect_identical(result3, TRUE)

  result4 <- run_now()
  expect_identical(result4, FALSE)
})

test_that("run_now doesn't go past a failed task", {
  later(~ stop("boom"), 0)
  later(~ {}, 0)
  expect_snapshot(error = TRUE, run_now())
  expect_true(run_now())
})

test_that("run_now wakes up when a background thread calls later()", {
  # Skip due to false positives on UBSAN
  skip_if(using_ubsan())
  skip_if_not_installed("Rcpp")

  env <- new.env()
  Rcpp::sourceCpp(system.file("bgtest.cpp", package = "later"), env = env)
  # The background task sleeps
  env$launchBgTask(1)

  x <- system.time({
    result <- run_now(3)
  })
  # Wait for up to 1.5 seconds (for slow systems)
  expect_lt(as.numeric(x[["elapsed"]]), 1.5)
  expect_true(result)
})

test_that("When callbacks have tied timestamps, they respect order of creation", {
  # Skip due to false positives on UBSAN
  skip_if(using_ubsan())

  expect_snapshot(testCallbackOrdering())

  skip_if_not_installed("Rcpp")
  Rcpp::sourceCpp(
    code = '
    #include <Rcpp.h>
    #include <later_api.h>

    void* max_seen = 0;

    void callback(void* data) {
      if (data < max_seen) {
        Rcpp::stop("Bad ordering detected");
      }
      max_seen = data;
    }

    // [[Rcpp::depends(later)]]
    // [[Rcpp::export]]
    void checkLaterOrdering() {
      max_seen = 0;
      for (size_t i = 0; i < 10000; i++) {
        later::later(callback, (void*)i, 0);
      }
    }
    '
  )
  checkLaterOrdering()
  while (!loop_empty()) {
    run_now(0.1)
  }
})


test_that("Callbacks cannot affect the caller", {
  # This is based on a pattern used in the callCC function. Normally, simply
  # touching `throw` will cause the expression to be evaluated and f() to return
  # early. (This test does not involve later.)
  f <- function() {
    delayedAssign("throw", return(100))
    g <- function() {
      throw
    }
    g()
    return(200)
  }
  expect_equal(f(), 100)

  # In the past, R_ToplevelExec() created a stack boundary that the early return
  # could not cross. Callbacks now run under R_UnwindProtect() without that
  # boundary, so the callback can return from f().
  f <- function() {
    delayedAssign("throw", return(100))
    later(function() {
      throw
    })

    run_now(1)
    return(200)
  }
  # jcheng 2024-10-24: Apparently this works now, maybe because having
  # RCPP_USING_UNWIND_PROTECT means we don't need to use R_ToplevelExec to call
  # callbacks?
  # expect_error(f())
  expect_identical(f(), 100)

  # In this case, f() should return normally, and then when g() causes later to
  # run the callback with `throw`, it should be an error -- there's no function
  # to return from because it (f()) already returned.
  f <- function() {
    delayedAssign("throw", return(100))
    later(function() {
      throw
    })
    return(200)
  }
  g <- function() {
    run_now(2)
  }
  expect_equal(f(), 200)
  expect_snapshot(error = TRUE, g())
})

test_that("Callback warnings reach calling handlers", {
  seen <- character()
  later(function() warning("warning from callback"), 0)

  withCallingHandlers(
    run_now(),
    warning = function(w) {
      seen <<- c(seen, conditionMessage(w))
      invokeRestart("muffleWarning")
    }
  )

  expect_identical(seen, "warning from callback")
})


test_that("interrupt and exception handling, R", {
  # =======================================================
  # Errors and interrupts in R callbacks
  # =======================================================

  # R error
  error_obj <- FALSE
  tryCatch(
    {
      later(function() {
        stop("oopsie")
      })
      run_now()
    },
    error = function(e) {
      error_obj <<- e
    }
  )
  expect_true(grepl("oopsie", error_obj$message))

  # interrupt
  interrupted <- FALSE
  tryCatch(
    {
      later(function() {
        rlang::interrupt()
        Sys.sleep(100)
      })
      run_now()
    },
    interrupt = function(e) {
      interrupted <<- TRUE
    }
  )
  expect_true(interrupted)
})

test_that("interrupt and exception handling, C++", {
  # Skip as cpp_error(4) test seen producing error on some platforms on rhub
  skip_on_cran()
  # Skip due to false positives on UBSAN
  skip_if(using_ubsan())
  # Skip on Windows i386 because of known bad behavior
  if (R.version$os == "mingw32" && R.version$arch == "i386") {
    skip("C++ exceptions in later callbacks are known bad on Windows i386")
  }
  # An R error that Rcpp carries through C++ frames needs Rcpp >= 1.0.10
  skip_if_not_installed("Rcpp", "1.0.10")

  # =======================================================
  # Exceptions in C++ callbacks
  # =======================================================

  # In these tests, in C++, later schedules a C++ callback in which an
  # exception is thrown or interrupt occurs.
  #
  # Some of these callbacks in turn call R functions.

  Rcpp::cppFunction(
    depends = "later",
    includes = '
      #include <later_api.h>
      #include <stdio.h>
      #include <sys/types.h>
      #include <unistd.h>
      #include <signal.h>
      #include <R_ext/libextern.h>

      extern "C" {
        LibExtern int R_interrupts_pending;
      }

      void oof(void* data) {
        int* v = (int*)data;
        int value = *v;
        delete v;

        if (value == 1) {
          throw std::runtime_error("This is a C++ exception.");

        } else if (value == 2) {
          // Throw an arbitrary object
          throw std::string();

        } else if (value == 3) {
          // Interrupt the interpreter
          Rf_onintr();
        } else if (value == 4) {
          // Calls R function via Rcpp, which interrupts.
          // sleeps.
          Function("r_interrupt")();

        } else if (value == 5) {
          // Calls R function via Rcpp which calls stop().
          Function("r_error")();

        } else if (value == 6) {
          // Calls the `r_error` function via R\'s C API instead of Rcpp.
          SEXP e;
          PROTECT(e = Rf_lang1(Rf_install("r_error")));

          Rf_eval(e, R_GlobalEnv);

          UNPROTECT(1);

        } else if (value == 7) {
          // An interrupt is pending when Rcpp looks for one. Rcpp then throws
          // an exception that is not a std::exception.
          R_interrupts_pending = 1;
          Rcpp::checkUserInterrupt();

        } else if (value == 8) {
          Rcpp::stop("This is an Rcpp error.");
        }
      }
    ',
    code = '
      void cpp_error(int value) {
        int* v = new int(value);
        later::later(oof, v, 0);
      }
    '
  )

  # cpp_error() searches in the global environment for these R functions, so we
  # need to define them there.
  .GlobalEnv$r_interrupt <- function() {
    rlang::interrupt()
  }
  .GlobalEnv$r_error <- function() {
    stop(errorCondition("oopsie", class = "later_test_error"))
  }
  on.exit(rm(r_interrupt, r_error, envir = .GlobalEnv), add = TRUE)

  error_obj <- NULL
  tryCatch(
    {
      cpp_error(1)
      run_now(Inf)
    },
    error = function(e) error_obj <<- e
  )
  expect_s3_class(error_obj, "error")
  expect_identical(conditionMessage(error_obj), "This is a C++ exception.")

  errored <- FALSE
  tryCatch(
    {
      cpp_error(2)
      run_now(-1)
    },
    error = function(e) errored <<- TRUE
  )
  expect_true(errored)

  # The condition that the R function raised is the one that arrives: it has
  # its class and its message. A C++ exception that later did not recognize
  # would arrive as an error with neither.
  error_obj <- NULL
  tryCatch(
    {
      cpp_error(5)
      run_now()
    },
    error = function(e) error_obj <<- e
  )
  expect_s3_class(error_obj, "later_test_error")
  expect_identical(conditionMessage(error_obj), "oopsie")

  error_obj <- NULL
  tryCatch(
    {
      cpp_error(6)
      run_now()
    },
    error = function(e) error_obj <<- e
  )
  expect_s3_class(error_obj, "later_test_error")
  expect_identical(conditionMessage(error_obj), "oopsie")

  error_obj <- NULL
  tryCatch(
    {
      cpp_error(8)
      run_now()
    },
    error = function(e) error_obj <<- e
  )
  expect_s3_class(error_obj, "error")
  expect_identical(conditionMessage(error_obj), "This is an Rcpp error.")

  interrupted <- FALSE
  tryCatch(
    {
      cpp_error(3)
      run_now()
    },
    interrupt = function(e) interrupted <<- TRUE
  )
  expect_true(interrupted)

  interrupted <- FALSE
  tryCatch(
    {
      cpp_error(4)
      run_now()
    },
    interrupt = function(e) interrupted <<- TRUE
  )
  expect_true(interrupted)

  # An interrupt arrives as an interrupt, and not as an error.
  outcome <- tryCatch(
    {
      cpp_error(7)
      run_now()
      "returned"
    },
    interrupt = function(e) "interrupt",
    error = function(e) "error"
  )
  expect_identical(outcome, "interrupt")

  # Each callback was taken from the queue before it ran.
  expect_true(loop_empty())
})

test_that("a background thread can schedule after run_now() is interrupted", {
  skip_on_cran()
  # Skip due to false positives on UBSAN
  skip_if(using_ubsan())
  skip_if_not_installed("Rcpp")

  # The task sleeps on a background thread, then (if `interrupt`) makes a user
  # interrupt pending, as R's signal handler does, and schedules complete().
  env <- new.env()
  Rcpp::sourceCpp(
    code = '
    #include <Rcpp.h>
    #include <later_api.h>
    #include <chrono>
    #include <thread>
    #include <R_ext/libextern.h>

    extern "C" {
      LibExtern int R_interrupts_pending;
    }

    static int completed = 0;

    class InterruptTask : public later::BackgroundTask {
      bool interrupt_;

    public:
      InterruptTask(bool interrupt) : interrupt_(interrupt) {}

    protected:
      void execute() {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (interrupt_) {
          R_interrupts_pending = 1;
        }
      }

      void complete() {
        completed++;
      }
    };

    // [[Rcpp::depends(later)]]
    // [[Rcpp::export]]
    void launchInterruptTask(bool interrupt) {
      (new InterruptTask(interrupt))->begin();
    }

    // [[Rcpp::export]]
    int completedTasks() {
      return completed;
    }
    ',
    env = env
  )

  # run_now() waits for a callback. The task wakes it, and it finds the
  # interrupt before it runs anything.
  x <- system.time({
    outcome <- tryCatch(
      {
        env$launchInterruptTask(TRUE)
        run_now(5)
        "returned"
      },
      interrupt = function(e) "interrupt"
    )
  })
  expect_identical(outcome, "interrupt")
  expect_lt(as.numeric(x[["elapsed"]]), 4)
  expect_identical(env$completedTasks(), 0L)

  # The interrupt left the wait with nothing locked: a second background
  # thread can schedule its callback. Both callbacks then run.
  env$launchInterruptTask(FALSE)
  end <- Sys.time() + 10
  while (env$completedTasks() < 2L && Sys.time() < end) {
    run_now(0.1)
  }
  expect_identical(env$completedTasks(), 2L)
  expect_true(loop_empty())
})

test_that("a large queue drains in reasonable time", {
  skip_on_cran()

  # The time to take the next callback from the queue must not grow in
  # proportion to the length of the queue.
  n <- 100000L
  x <- 0L
  f <- function() x <<- x + 1L
  loop <- create_loop(parent = NULL)
  on.exit(destroy_loop(loop), add = TRUE)

  elapsed <- system.time({
    for (i in seq_len(n)) {
      later(f, loop = loop)
    }
    result <- run_now(loop = loop)
  })

  expect_true(result)
  expect_identical(x, n)
  expect_true(loop_empty(loop))
  expect_lt(as.numeric(elapsed[["elapsed"]]), 60)
})

test_that("arguments are checked", {
  f <- function() NULL
  expect_snapshot(error = TRUE, later(f, "a"))
  expect_snapshot(error = TRUE, later(f, c(1, 2)))
  expect_snapshot(error = TRUE, run_now("a"))
  expect_snapshot(error = TRUE, run_now(numeric()))
  expect_snapshot(error = TRUE, later_fd(f, "a"))
  expect_snapshot(error = TRUE, later_fd(f, 0L, timeout = "a"))
  expect_snapshot(error = TRUE, run_now(all = NULL))
  expect_snapshot(error = TRUE, run_now(all = c(TRUE, FALSE)))
  expect_snapshot(error = TRUE, run_now(all = "FALSE"))
  expect_true(loop_empty())

  # Delays and timeouts can be integers or logicals, as before.
  later(f, 0L)
  expect_true(run_now(FALSE))
  # NA for `all` counts as TRUE.
  later(f)
  later(f)
  expect_true(run_now(all = NA))
  expect_true(loop_empty())
  # A number for `all` is a logical, as before.
  later(f)
  later(f)
  expect_true(run_now(all = 0))
  expect_false(loop_empty())
  expect_true(run_now(all = 1L))
  expect_true(loop_empty())
})
