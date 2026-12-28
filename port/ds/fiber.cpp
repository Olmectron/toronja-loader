// Fibers (fiber.h)
#ifndef DS_SEAT  // (once in the program: core.h)
#include "fiber.h"

#include <stdint.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>

namespace ds {
struct Fib {
    void *h;
};
struct Start {
    void (*fn)(void *);
    void *arg;
};
static void WINAPI fib_entry(void *p) {
    Start s = *(Start *)p;
    delete (Start *)p;
    s.fn(s.arg);
    abort();
}
Fib *fib_new(void (*fn)(void *), void *arg, size_t stack) {
    Fib *f = new Fib;
    f->h = CreateFiber(stack, fib_entry, new Start{fn, arg});
    return f;
}
Fib *fib_self() {
    thread_local Fib me{nullptr};
    if (!me.h) me.h = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(nullptr);
    return &me;
}
void fib_switch(Fib *, Fib *to) { SwitchToFiber(to->h); }
}  // namespace ds

#elif defined(__aarch64__)

// the callee-saved registers (x19-x30, d8-d15) go on the stack being left, its sp into *save; then the other's are taken from its
extern "C" void ds_fib_swap(void **save, void *load);
extern "C" void ds_fib_start();
asm(R"(
.text
.global ds_fib_swap
.type ds_fib_swap, %function
ds_fib_swap:
    sub sp, sp, #160
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    mov x2, sp
    str x2, [x0]
    mov sp, x1
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldp d8, d9, [sp, #96]
    ldp d10, d11, [sp, #112]
    ldp d12, d13, [sp, #128]
    ldp d14, d15, [sp, #144]
    add sp, sp, #160
    ret
.global ds_fib_start
.type ds_fib_start, %function
ds_fib_start:
    mov x0, x20
    blr x19
    brk #0
)");

namespace ds {
struct Fib {
    void *sp;
};
Fib *fib_new(void (*fn)(void *), void *arg, size_t stack) {
    Fib *f = new Fib;
    char *mem = (char *)aligned_alloc(16, stack);
    uint64_t *sp = (uint64_t *)(mem + stack) - 20;  // (the 160 bytes ds_fib_swap takes off when it first switches to it)
    for (int i = 0; i < 20; i++) sp[i] = 0;
    sp[0] = (uint64_t)fn;              // x19
    sp[1] = (uint64_t)arg;             // x20
    sp[11] = (uint64_t)ds_fib_start;   // x30: where its ret goes
    f->sp = sp;
    return f;
}
Fib *fib_self() {
    thread_local Fib me{nullptr};
    return &me;
}
void fib_switch(Fib *from, Fib *to) { ds_fib_swap(&from->sp, to->sp); }
}  // namespace ds

#else
#include <ucontext.h>

namespace ds {
struct Fib {
    ucontext_t uc;
};
Fib *fib_new(void (*fn)(void *), void *arg, size_t stack) {
    Fib *f = new Fib;
    getcontext(&f->uc);
    f->uc.uc_stack.ss_sp = malloc(stack);
    f->uc.uc_stack.ss_size = stack;
    f->uc.uc_link = nullptr;
    makecontext(&f->uc, (void (*)())fn, 1, arg);
    return f;
}
Fib *fib_self() {
    thread_local Fib me;
    return &me;
}
void fib_switch(Fib *from, Fib *to) { swapcontext(&from->uc, &to->uc); }
}  // namespace ds
#endif
#endif  // DS_SEAT
