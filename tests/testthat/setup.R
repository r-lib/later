# Loads nanonext, if it is installed, before a test creates a thread.
#
# nanonext starts threads when it loads, and they run until R exits. If a
# thread of later has ended before that, the C library gives its stack and
# thread-local storage to one of them. valgrind then reports that storage as
# possibly lost at exit, with the stack trace of the thread of later that
# first allocated it. With nanonext loaded first, those reports name
# nanonext.
#
# Does nothing if nanonext is not installed.
requireNamespace("nanonext", quietly = TRUE)
