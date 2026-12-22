// Fibers: stacks of their own that one host thread switches between, in user mode, at the cost of a call. The recompiled ARM7 runs on
// them: it goes on a slice at a time inside the ARM9's time (sys_advance), which a host thread's handoff (a lock and a wake-up, tens of
// microseconds on the console) could never do thousands of times a frame. On the console (aarch64) a few instructions of our own; on
// Windows (the PC runner) the system's fibers, which keep the stack limits its stack checks read.
#pragma once
#include <stddef.h>

namespace ds {

struct Fib;
Fib *fib_new(void (*fn)(void *), void *arg, size_t stack);  // not started: the first switch to it calls fn(arg), which must never return
Fib *fib_self();                                           // the running host thread's own (made the first time)
void fib_switch(Fib *from, Fib *to);                       // from: the running one, saved; to goes on where it left off

}  // namespace ds
