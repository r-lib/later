# run_now doesn't go past a failed task

    Code
      run_now()
    Condition
      Error:
      ! boom

# When callbacks have tied timestamps, they respect order of creation

    Code
      testCallbackOrdering()

# Callbacks cannot affect the caller

    Code
      g()
    Condition
      Error:
      ! no function to return from, jumping to top level

# arguments are checked

    Code
      later(f, "a")
    Condition
      Error:
      ! `delay` must be a single number.

---

    Code
      later(f, c(1, 2))
    Condition
      Error:
      ! `delay` must be a single number.

---

    Code
      run_now("a")
    Condition
      Error:
      ! `timeoutSecs` must be a single number.

---

    Code
      run_now(numeric())
    Condition
      Error:
      ! `timeoutSecs` must be a single number.

---

    Code
      later_fd(f, "a")
    Condition
      Error:
      ! `readfds` must be a numeric vector.

---

    Code
      later_fd(f, 0L, timeout = "a")
    Condition
      Error:
      ! `timeout` must be a number.

---

    Code
      run_now(all = NULL)
    Condition
      Error:
      ! `all` must be a single logical value.

---

    Code
      run_now(all = c(TRUE, FALSE))
    Condition
      Error:
      ! `all` must be a single logical value.

---

    Code
      run_now(all = "FALSE")
    Condition
      Error:
      ! `all` must be a single logical value.

