test_that("Private event loop changes current_loop()", {
  expect_identical(current_loop(), global_loop())

  with_temp_loop({
    expect_false(identical(current_loop(), global_loop()))
  })
})

test_that("Private event loop runs only its own tasks", {
  x <- 0
  later(
    ~ {
      x <<- 1
    },
    0
  )
  with_temp_loop({
    expect_true(loop_empty())

    later(
      ~ {
        x <<- 2
      }
    )
    run_now()

    expect_identical(x, 2)

    run_now(loop = global_loop())
    expect_identical(x, 1)
  })
})

test_that("Private event loops", {
  l <- create_loop(parent = NULL)
  x <- 0

  expect_true(exists_loop(l))

  with_loop(l, {
    later(function() x <<- x + 1)
    run_now()
  })
  expect_equal(x, 1)

  with_loop(l, {
    later(function() x <<- x + 1)
    run_now()

    later(function() x <<- x + 1)
    later(function() x <<- x + 1)
  })
  expect_equal(x, 2)

  with_loop(l, run_now())
  expect_equal(x, 4)

  destroy_loop(l)
  expect_false(exists_loop(l))

  # Can't run later-y things with destroyed loop
  expect_snapshot(error = TRUE, with_loop(l, later(function() message("foo"))))
  expect_snapshot(error = TRUE, run_now(loop = l))

  # GC with functions in destroyed loops, even if callback isn't executed.
  l <- create_loop(parent = NULL)
  x <- 0
  gc()
  with_loop(l, {
    later(
      local({
        reg.finalizer(environment(), function(e) x <<- x + 1)
        function() message("foo")
      })
    )
  })
  gc()
  expect_identical(x, 0)

  destroy_loop(l)
  gc()
  expect_identical(x, 1)

  # A GC'd loop object will cause its queue to be deleted, which will allow GC
  # of any resources
  l <- create_loop(parent = NULL)
  x <- 0
  gc()
  with_loop(l, {
    later(
      local({
        reg.finalizer(environment(), function(e) x <<- x + 1)
        function() message("foo")
      })
    )
  })
  gc()
  expect_identical(x, 0)

  # Delete the reference to the loop, and GC. This causes the queue to be
  # deleted, which removes references to items in the queue. However, the items
  # in the queue won't be GC'd yet. (At least not as of R 3.5.2.)
  rm(l)
  gc()
  expect_identical(x, 0)

  # A second GC triggers the finalizer for an item that was in the queue.
  gc()
  expect_identical(x, 1)

  # Can't destroy global loop
  expect_snapshot(error = TRUE, destroy_loop(global_loop()))
})


test_that("Temporary event loops", {
  l <- NULL
  x <- 0
  with_temp_loop({
    l <- current_loop()
    later(function() x <<- x + 1)
    run_now()
  })

  expect_false(exists_loop(l))
  expect_snapshot(
    error = TRUE,
    with_loop(l, {
      later(function() x <<- x + 1)
      run_now()
    })
  )

  # Test GC
  # Make sure that items captured in later callbacks are GC'd after the callback
  # is executed.
  x <- 0
  with_temp_loop({
    later(
      local({
        reg.finalizer(environment(), function(e) x <<- x + 1)
        function() 1
      })
    )
    gc()
    run_now()
  })
  expect_identical(x, 0)
  gc()
  expect_identical(x, 1)

  # Test that objects are GC'd after loop is destroyed, even if callback hasn't
  # been executed.
  x <- 0
  with_temp_loop({
    later(
      local({
        reg.finalizer(environment(), function(e) x <<- x + 1)
        function() 1
      })
    )
    run_now()

    later(
      local({
        e <- environment()
        reg.finalizer(environment(), function(e) x <<- x + 1)
        function() 1
      })
    )
    gc()
  })
  expect_identical(x, 1)
  gc()
  expect_identical(x, 2)
})

test_that("Destroying loop and loop ID", {
  l <- create_loop()
  expect_true(is.integer(l$id))
  expect_true(destroy_loop(l))
  expect_false(exists_loop(l))

  # Should return false on subsequent calls to destroy_loop()
  expect_false(destroy_loop(l))
  # Destroying a second time shouldn't cause warnings.
  expect_silent(destroy_loop(l))
})

test_that("Can't destroy current loop", {
  errored <- FALSE
  with_temp_loop({
    later(function() {
      # We can't do expect_error in a later() callback, so use a tryCatch
      # instead to check that an error occurs.
      tryCatch(
        destroy_loop(current_loop()),
        error = function(e) {
          errored <<- TRUE
        }
      )
    })
    run_now()
  })

  expect_true(errored)
})

test_that("Can't GC current loop", {
  collected <- FALSE
  l <- create_loop()
  reg.finalizer(l, function(x) {
    collected <<- TRUE
  })
  with_loop(l, {
    rm(l, inherits = TRUE)
    gc()
    gc()
  })
  expect_false(collected)
  gc()
  expect_true(collected)
})


test_that("When auto-running a child loop, it will be reported as current_loop()", {
  l <- create_loop(parent = global_loop())
  x <- NULL
  later(
    function() {
      x <<- current_loop()
    },
    loop = l
  )
  run_now(loop = global_loop())
  expect_identical(x, l)
})


test_that("CallbackRegistry exists until its callbacks are run", {
  # If the R loop handle object is GC'd, it doesn't necessarily destroy the
  # underlying CallbackRegistry (in C++). The CallbackRegistry is only destroyed
  # when the R loop handle is GC'd AND the CallbackRegistry contains no more
  # callbacks.
  x <- 0
  callback <- function() {
    x <<- x + 1
  }
  local({
    l <- create_loop()
    later(callback, loop = l)
  })
  gc()
  run_now()
  expect_identical(x, 1)
})

test_that("Auto-running grandchildren loops", {
  l1_ran <- FALSE
  l11_ran <- FALSE
  l12_ran <- FALSE
  l13_ran <- FALSE
  l2_ran <- FALSE
  l21_ran <- FALSE
  l22_ran <- FALSE
  l23_ran <- FALSE

  l1 <- create_loop()
  l2 <- create_loop(parent = NULL)

  # l1 should auto-run, along with l11 and l12. l13 should not, because it has
  # no parent.
  with_loop(l1, {
    later(function() l1_ran <<- TRUE)
    l11 <- create_loop()
    l12 <- create_loop()
    l13 <- create_loop(parent = NULL)
    later(function() l11_ran <<- TRUE, loop = l11)
    later(function() l12_ran <<- TRUE, loop = l12)
    later(function() l13_ran <<- TRUE, loop = l13)
  })

  # None of these should auto-run, because l2 has no parent.
  with_loop(l2, {
    later(function() l2_ran <<- TRUE)
    l21 <- create_loop()
    l22 <- create_loop()
    l23 <- create_loop(parent = NULL)
    later(function() l21_ran <<- TRUE, loop = l21)
    later(function() l22_ran <<- TRUE, loop = l22)
    later(function() l23_ran <<- TRUE, loop = l23)
  })

  run_now()
  expect_true(l1_ran)
  expect_true(l11_ran)
  expect_true(l12_ran)
  expect_false(l13_ran)
  expect_false(l2_ran)
  expect_false(l21_ran)
  expect_false(l22_ran)
  expect_false(l23_ran)
})

test_that("Grandchildren loops whose parent is destroyed should not autorun", {
  l_ran <- 0
  l1_ran <- 0
  l <- create_loop()

  with_loop(l, {
    later(function() l_ran <<- l_ran + 1)
    l1 <- create_loop()
    later(function() l1_ran <<- l1_ran + 1, loop = l1)
  })

  notify_r_ref_deleted(l)
  run_now()
  # l will run, because the underlying registry exists until empty. It also
  # causes l1 to run.
  expect_identical(l_ran, 1)
  expect_identical(l1_ran, 1)
  expect_false(exists_loop(l))
  # l1 should still exist because we still have a reference to it.
  expect_true(exists_loop(l1))

  # Schedule another function that we don't expect to actually run.
  # Use finalizer to keep
  l1_finalized <- FALSE
  later(
    local({
      reg.finalizer(environment(), function(e) l1_finalized <<- TRUE)
      function() l1_ran <<- l1_ran + 1
    }),
    loop = l1
  )
  run_now()
  # l1 won't run again
  expect_identical(l1_ran, 1)
  expect_true(exists_loop(l1))
  expect_false(l1_finalized)
  # If the reference is lost (like when the loop handle is GC'd) l1 will take
  # effect immediately.
  expect_true(notify_r_ref_deleted(l1))
  expect_false(exists_loop(l1))
  gc() # Make the finalizer run
  expect_true(l1_finalized)
})


test_that("Removing parent loop allows loop to be deleted", {
  # Create parent loop, then create a child loop, then add a finalizer to a
  # callback (actually, the env for the callback) in the child loop.
  l <- create_loop()
  l1 <- create_loop(parent = l)

  x <- 0
  with_loop(l1, {
    later(
      local({
        reg.finalizer(environment(), function(e) x <<- x + 1)
        function() NULL
      })
    )
  })

  # Removing the ref to the child should NOT cause the finalizer to run -- the
  # loop won't actually be destroyed because it (A) has a parent AND (B) has a
  # callback. notify_r_ref_deleted(l1)
  rm(l1)
  gc()
  gc()
  expect_identical(x, 0)

  # If we destroy the parent loop, then the finalizer will be called, because
  # even though the child loop has a callback, it no longer has a parent.
  # Because both the handle and its parent have been GC'd, there's no way to run
  # callbacks in the child, so the internal representation of the child loop can
  # be deleted, along with all the callbacks it contains.
  rm(l)
  # Use 2 GC's because the first causes the loops to be GC'd; the second causes
  # the function that was queued in a loop to be GC'd.
  gc()
  gc()
  expect_identical(x, 1)
})

test_that("Interrupt while running in private loop won't result in stuck loop", {
  l <- create_loop()
  later(
    function() {
      rlang::interrupt()
    },
    loop = l
  )
  tryCatch(
    {
      run_now(loop = l)
    },
    interrupt = function(e) NULL
  )
  expect_identical(current_loop(), global_loop())

  tryCatch(
    {
      with_loop(l, {
        rlang::interrupt()
      })
    },
    interrupt = function(e) NULL
  )
  expect_identical(current_loop(), global_loop())
})

test_that("list_queue", {
  l <- create_loop(parent = NULL)
  q <- NULL
  f <- function() 1 # A dummy function

  with_loop(l, {
    later(f)
    q <- list_queue()
  })
  expect_equal(length(q), 1)
  expect_identical(q[[1]]$callback, f)

  with_loop(l, {
    run_now()
    q <- list_queue()
  })
  expect_equal(length(q), 0)

  with_loop(l, {
    later(f)
    later(f)
    later(sum)
    q <- list_queue()
  })
  expect_equal(length(q), 3)
  expect_identical(q[[1]]$callback, f)
  expect_identical(q[[2]]$callback, f)
  expect_identical(q[[3]]$callback, sum)

  # Empty the queue by calling run now. Also test calling list_queue by passing
  # in a loop handle.
  with_loop(l, run_now())
  q <- list_queue(l)
  expect_equal(length(q), 0)

  destroy_loop(l)
  expect_snapshot(error = TRUE, list_queue(l))
})

test_that("next_op_secs works", {
  loop <- with_temp_loop({
    expect_identical(next_op_secs(), Inf)

    later(function() {}, 0)
    expect_true(next_op_secs() <= 0)
    run_now()

    later(function() {}, 0.1)
    expect_true(next_op_secs() <= 0.1)
    run_now(2)

    current_loop()
  })
  expect_snapshot(error = TRUE, next_op_secs(loop))
})

test_that("parameter validation works", {
  loop <- create_loop(parent = NULL)
  expect_snapshot(error = TRUE, with_loop(loop, destroy_loop(loop)))
  expect_true(destroy_loop(loop))
  expect_false(destroy_loop(loop))
  expect_snapshot(error = TRUE, with_loop(loop, {}))
  expect_snapshot(error = TRUE, loop_empty(loop))
  expect_snapshot(error = TRUE, create_loop(parent = "invalid"))
})

test_that("print.event_loop works correctly", {
  loop <- create_loop(parent = NULL)

  output <- capture.output(print(loop))
  expect_match(output, "<event loop> ID: [0-9]+")

  destroy_loop(loop)
  output_destroyed <- capture.output(print(loop))
  expect_match(output_destroyed, "\\(destroyed\\)")
})

test_that("esoteric error handlers", {
  loop <- create_loop(parent = NULL)
  expect_snapshot(error = TRUE, notify_r_ref_deleted(global_loop()))
  expect_snapshot(error = TRUE, with_loop(loop, notify_r_ref_deleted(loop)))
  expect_snapshot(error = TRUE, {
    with_loop(loop, {
      .loops[[as.character(loop$id)]] <- NULL
      current_loop()
    })
  })
})

# The tests from here on create loops. They come after the test above, which
# has the id of a loop in its snapshot.

test_that("Recursive idle checks include callbacks in descendant loops", {
  child <- create_loop()
  grandchild <- create_loop(parent = child)
  cancel <- later(function() NULL, 60, loop = grandchild)
  on.exit({
    destroy_loop(grandchild)
    destroy_loop(child)
  })

  expect_true(loop_empty(global_loop()))
  expect_true(loop_empty(child))
  expect_false(loop_empty(grandchild))
  expect_false(idle(global_loop()$id, recursive = TRUE))
  expect_false(idle(child$id, recursive = TRUE))

  expect_true(cancel())
  expect_true(idle(global_loop()$id, recursive = TRUE))
})

test_that("Recursive idle checks include later_fd waits in descendant loops", {
  skip_if_not_installed("nanonext")

  child <- create_loop()
  on.exit(destroy_loop(child))
  s1 <- nanonext::socket(listen = "inproc://nanotest-recursive-idle")
  on.exit(close(s1), add = TRUE)
  s2 <- nanonext::socket(dial = "inproc://nanotest-recursive-idle")
  on.exit(close(s2), add = TRUE)
  fd1 <- nanonext::opt(s1, "recv-fd")

  cancel <- later_fd(function(x) NULL, fd1, loop = child)
  expect_true(loop_empty(global_loop()))
  expect_false(idle(global_loop()$id, recursive = TRUE))

  expect_true(cancel())
  end <- Sys.time() + 5
  while (!idle(global_loop()$id, recursive = TRUE) && Sys.time() < end) {
    Sys.sleep(0.05)
  }
  expect_true(idle(global_loop()$id, recursive = TRUE))
})

test_that("An error in a child loop restores the current loop and keeps the queue", {
  parent <- create_loop(parent = NULL)
  child <- create_loop(parent = parent)
  other <- create_loop(parent = NULL)
  ran <- character()

  later(function() ran <<- c(ran, "parent"), loop = parent)
  later(function() stop("child boom"), loop = child)
  later(function() ran <<- c(ran, "child 1"), loop = child)
  later(function() ran <<- c(ran, "child 2"), loop = child)

  # The current loop is neither the loop that runs nor the loop of the
  # callback that fails.
  with_loop(other, {
    expect_error(run_now(loop = parent), "child boom")
    expect_identical(current_loop(), other)
  })
  expect_identical(current_loop(), global_loop())
  expect_identical(ran, "parent")
  expect_false(loop_empty(child))

  # The callbacks that follow the one that failed are still there, and a
  # second run takes them in order.
  with_loop(other, {
    expect_true(run_now(loop = parent))
    expect_identical(current_loop(), other)
  })
  expect_identical(ran, c("parent", "child 1", "child 2"))
  expect_true(loop_empty(child))

  # The loops run as before.
  later(function() ran <<- c(ran, "again"), loop = child)
  expect_true(run_now(loop = parent))
  expect_identical(ran, c("parent", "child 1", "child 2", "again"))
})

test_that("Functions are released after a run, an error, a cancel and a destroy", {
  # Schedules a function, with `schedule()`, that keeps an object alive.
  # Returns a function that reports whether that object has been collected.
  track <- function(schedule) {
    collected <- FALSE
    schedule(
      local({
        reg.finalizer(environment(), function(e) collected <<- TRUE)
        function() NULL
      })
    )
    function() {
      gc()
      collected
    }
  }
  loop <- create_loop(parent = NULL)

  # Normal run
  released <- track(function(f) later(f, loop = loop))
  expect_false(released())
  expect_true(run_now(loop = loop))
  expect_true(released())

  # The callback raises an error
  released <- track(function(f) {
    later(
      function() {
        f()
        stop("boom")
      },
      loop = loop
    )
  })
  expect_false(released())
  outcome <- tryCatch(
    {
      run_now(loop = loop)
      "returned"
    },
    error = function(e) conditionMessage(e)
  )
  expect_identical(outcome, "boom")
  expect_true(released())
  expect_true(loop_empty(loop))

  # Cancel
  cancel <- NULL
  released <- track(function(f) cancel <<- later(f, 10, loop = loop))
  expect_false(released())
  expect_true(cancel())
  expect_true(released())

  # The loop is destroyed with the callback in its queue
  released <- track(function(f) later(f, 10, loop = loop))
  expect_false(released())
  expect_true(destroy_loop(loop))
  expect_true(released())

  # The loop does not exist: nothing is scheduled
  released <- track(function(f) {
    expect_error(execLater(f, 0, loop$id), "CallbackRegistry does not exist")
  })
  expect_true(released())
})

test_that("A callback can destroy a sibling loop that has callbacks queued", {
  parent <- create_loop(parent = NULL)
  l1 <- create_loop(parent = parent)
  l2 <- create_loop(parent = parent)
  l3 <- create_loop(parent = parent)
  ran <- character()
  destroyed <- NULL
  collected <- FALSE

  # The children run in order of creation, so l1 runs first.
  later(function() destroyed <<- destroy_loop(l2), loop = l1)
  later(function() ran <<- c(ran, "l1"), loop = l1)
  later(function() ran <<- c(ran, "l2"), loop = l2)
  later(
    local({
      reg.finalizer(environment(), function(e) collected <<- TRUE)
      function() ran <<- c(ran, "l2")
    }),
    loop = l2
  )
  later(function() ran <<- c(ran, "l3"), loop = l3)

  expect_true(run_now(loop = parent))
  expect_true(destroyed)
  expect_false(exists_loop(l2))
  # The callbacks of l2 were due, but they went with their loop.
  expect_identical(ran, c("l1", "l3"))
  gc()
  expect_true(collected)
  expect_identical(current_loop(), global_loop())

  # A callback destroys the parent of its loop. The loop goes on to the end of
  # its own queue. The siblings that have not run yet do not run: nothing
  # refers to them as children any more.
  ran <- character()
  later(function() destroyed <<- destroy_loop(parent), loop = l1)
  later(function() ran <<- c(ran, "l1"), loop = l1)
  later(function() ran <<- c(ran, "l3"), loop = l3)
  expect_true(run_now(loop = parent))
  expect_true(destroyed)
  expect_false(exists_loop(parent))
  expect_identical(ran, "l1")
  expect_true(exists_loop(l1))
  expect_true(exists_loop(l3))
  expect_false(loop_empty(l3))
  expect_identical(current_loop(), global_loop())

  # l3 has no parent now, so it only runs when asked.
  expect_true(run_now(loop = l3))
  expect_identical(ran, c("l1", "l3"))
})

test_that("A loop with no handle can run a last callback that calls run_now()", {
  # The child loop has no R handle when it runs, so it is removed as soon as
  # it is empty. The run_now() inside its last callback finds it empty, and
  # removes it while the outer run_now() is still running it.
  parent <- create_loop(parent = NULL)
  inner <- NULL
  id <- NULL
  callback <- function() {
    # Something for the inner run to do: a run that finds nothing to run
    # returns before it removes any loop.
    later(function() NULL, loop = parent)
    inner <<- list(
      ran = run_now(loop = parent),
      current = getCurrentRegistryId(),
      exists = existsCallbackRegistry(id)
    )
  }
  local({
    child <- create_loop(parent = parent)
    id <<- child$id
    later(callback, loop = child)
  })
  gc()
  # The handle is gone, but the loop is not: it has a parent and a callback.
  expect_true(existsCallbackRegistry(id))

  expect_true(run_now(loop = parent))
  expect_identical(inner, list(ran = TRUE, current = id, exists = FALSE))
  expect_false(existsCallbackRegistry(id))
  expect_identical(current_loop(), global_loop())
  expect_true(loop_empty(parent))
  expect_false(run_now(loop = parent))
})

test_that("destroying a loop during a later_fd() wait releases the function", {
  skip_if_not_installed("nanonext")

  s1 <- nanonext::socket(listen = "inproc://nanotest4")
  on.exit(close(s1))
  s2 <- nanonext::socket(dial = "inproc://nanotest4")
  on.exit(close(s2), add = TRUE)
  fd1 <- nanonext::opt(s1, "recv-fd")

  # Schedules a function, with `schedule()`, that keeps an object alive.
  # Returns a function that reports whether that object has been collected.
  ran <- FALSE
  track <- function(schedule) {
    collected <- FALSE
    schedule(
      local({
        reg.finalizer(environment(), function(e) collected <<- TRUE)
        function(x) ran <<- TRUE
      })
    )
    function() {
      gc()
      collected
    }
  }
  expect_true(loop_empty())

  # The wait ends after the loop is gone. Its function is never called, and
  # is released by a callback on the global loop.
  loop <- create_loop(parent = NULL)
  cancel <- NULL
  released <- track(function(f) {
    cancel <<- later_fd(f, fd1, timeout = 0.2, loop = loop)
  })
  expect_false(loop_empty(loop))
  expect_true(destroy_loop(loop))
  expect_false(released())
  expect_true(run_now(5))
  expect_true(released())
  expect_false(ran)
  expect_false(cancel())
  expect_true(loop_empty())

  # The wait is cancelled after the loop is gone. The cancel releases the
  # function, and nothing is scheduled.
  loop <- create_loop(parent = NULL)
  released <- track(function(f) {
    cancel <<- later_fd(f, fd1, timeout = 30, loop = loop)
  })
  expect_true(destroy_loop(loop))
  expect_false(released())
  expect_true(cancel())
  expect_true(released())
  expect_false(cancel())
  expect_false(ran)
})
