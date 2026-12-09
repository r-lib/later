test_that("header and DLL API versions match", {
  skip_if_not_installed("Rcpp")

  Rcpp::cppFunction(
    code = '
      int later_dll_api_version() {
        int (*dll_api_version)() = (int (*)()) R_GetCCallable("later", "apiVersion");
        return (*dll_api_version)();
      }
    '
  )

  Rcpp::cppFunction(
    depends = 'later',
    includes = '
      #include <later_api.h>
    ',
    code = '
      int later_h_api_version() {
        return LATER_H_API_VERSION;
      }
    '
  )

  expect_identical(later_dll_api_version(), later_h_api_version())
})

test_that("logLevel works", {
  current <- later:::logLevel()
  expect_true(current %in% c("OFF", "ERROR", "WARN", "INFO", "DEBUG"))

  previous <- later:::logLevel("DEBUG")
  expect_equal(previous, current)
  expect_equal(later:::logLevel(), "DEBUG")

  expect_equal(later:::logLevel(current), "DEBUG")
  expect_equal(later:::logLevel(), current)
})

# Compiles C code against later_api.h with `R CMD SHLIB`, as a package with
# `LinkingTo: later` would, and loads the result. Returns a function that
# calls a routine of that shared object by name.
compile_c <- function(code) {
  dir <- tempfile("later-c-api-")
  dir.create(dir)
  include <- normalizePath(
    system.file("include", package = "later"),
    winslash = "/"
  )
  writeLines(code, file.path(dir, "capi.c"))
  writeLines(
    sprintf('PKG_CPPFLAGS = -I"%s"', include),
    file.path(dir, "Makevars")
  )

  owd <- setwd(dir)
  on.exit(setwd(owd))
  out <- suppressWarnings(system2(
    file.path(R.home("bin"), "R"),
    c("CMD", "SHLIB", "capi.c"),
    stdout = TRUE,
    stderr = TRUE
  ))
  lib <- file.path(dir, paste0("capi", .Platform$dynlib.ext))
  if (!file.exists(lib)) {
    stop(paste(c("Could not compile C code:", out), collapse = "\n"))
  }

  dll <- dyn.load(lib)
  function(name, ...) .Call(getNativeSymbolInfo(name, dll), ...)
}

test_that("later_api.h works from C", {
  capi <- compile_c(
    '
    #include <later_api.h>

    static int count = 0;
    static int fd_count = 0;
    static double bg_result = 0;

    SEXP c_init(void) {
      later_exec(NULL, NULL, 0, GLOBAL_LOOP);
      later_fd_exec(NULL, NULL, 0, NULL, 0, GLOBAL_LOOP);
      return R_NilValue;
    }

    SEXP c_versions(void) {
      SEXP out = PROTECT(Rf_allocVector(INTSXP, 2));
      INTEGER(out)[0] = LATER_H_API_VERSION;
      INTEGER(out)[1] = later_api_version_runtime();
      UNPROTECT(1);
      return out;
    }

    static void increment(void *data) {
      count += *(int *) data;
    }

    SEXP c_later(SEXP secs) {
      static int by = 10;
      later_exec(increment, &by, Rf_asReal(secs), GLOBAL_LOOP);
      return R_NilValue;
    }

    static void fd_ready(int *ready, void *data) {
      (void) ready;
      fd_count += *(int *) data;
    }

    SEXP c_later_fd(void) {
      static int by = 1;
      later_fd_exec(fd_ready, &by, 0, NULL, 0, GLOBAL_LOOP);
      return R_NilValue;
    }

    typedef struct {
      double input;
      double output;
      int fail;
    } Work;

    // Background thread: no R API here.
    static void work_execute(void *data) {
      Work *work = (Work *) data;
      work->output = work->input * 2;
    }

    // Main thread.
    static void work_complete(void *data) {
      Work *work = (Work *) data;
      double output = work->output;
      int fail = work->fail;
      free(work);
      if (fail) {
        Rf_error("complete() failed");
      }
      bg_result = output;
    }

    SEXP c_background(SEXP input, SEXP fail) {
      Work *work = (Work *) malloc(sizeof(Work));
      if (work == NULL) {
        Rf_error("out of memory");
      }
      work->input = Rf_asReal(input);
      work->output = 0;
      work->fail = Rf_asLogical(fail);
      int err = later_background_task(work_execute, work_complete, work);
      if (err) {
        free(work);
      }
      return Rf_ScalarInteger(err);
    }

    SEXP c_state(void) {
      SEXP out = PROTECT(Rf_allocVector(REALSXP, 3));
      REAL(out)[0] = count;
      REAL(out)[1] = fd_count;
      REAL(out)[2] = bg_result;
      UNPROTECT(1);
      return out;
    }
    '
  )

  # Runs the global loop until `done()` is true, for at most 10 seconds.
  run_until <- function(done) {
    end <- Sys.time() + 10
    while (!done() && Sys.time() < end) {
      run_now(0.1)
    }
  }

  # No "called in uninitialized state" warning after the initializing calls.
  messages <- capture.output(type = "message", {
    capi("c_init")
    capi("c_later", 0)
    capi("c_later_fd")
  })
  expect_identical(messages, character())

  versions <- capi("c_versions")
  expect_identical(versions[1], versions[2])

  # later_exec()
  expect_identical(capi("c_state")[1], 0)
  run_now()
  expect_identical(capi("c_state")[1], 10)
  capi("c_later", 0.2)
  run_now()
  expect_identical(capi("c_state")[1], 10)
  run_until(function() capi("c_state")[1] == 20)
  expect_identical(capi("c_state")[1], 20)

  # later_fd_exec()
  run_until(function() capi("c_state")[2] == 1)
  expect_identical(capi("c_state")[2], 1)

  # later_background_task()
  expect_identical(capi("c_background", 21, FALSE), 0L)
  run_until(function() capi("c_state")[3] == 42)
  expect_identical(capi("c_state")[3], 42)

  # An R error in complete() reaches the caller of run_now().
  expect_identical(capi("c_background", 1, TRUE), 0L)
  expect_error(run_until(function() FALSE), "complete() failed", fixed = TRUE)
  expect_identical(capi("c_state")[3], 42)
  expect_true(loop_empty())
})
