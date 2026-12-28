// How much of the heap malloc has taken so far, in bytes. Not mallinfo().arena, the same figure: newlib's mallinfo goes through every
// free block with malloc's lock held, and every thread that wants memory waits.
#pragma once
#ifdef TORONJA_DESKTOP
inline unsigned long long heap_given(const char *) { return 0; }
#else
#include <unistd.h>
inline unsigned long long heap_given(const char *start) {
    const char *const end = (const char *)sbrk(0);
    return end > start ? end - start : 0;
}
#endif
