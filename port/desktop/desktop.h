// Force-included in every file of the desktop build (tools/pc/build_pc.py): what the runtime expects of a Unix, for MinGW.
#pragma once
#ifdef __cplusplus
#include "../card.h"
#include <algorithm>
#include <pthread.h>
#define pthread_setname_np(name) ((void)0)
#define pthread_set_qos_class_self_np(a, b) ((void)0)
#define QOS_CLASS_USER_INTERACTIVE 0
#define QOS_CLASS_USER_INITIATED 0
#define QOS_CLASS_DEFAULT 0
#define MAP_ANON 0x20
#ifdef _WIN32
#include "../pc/win/compat.h"
#include <cstdlib>
#include <malloc.h>
#include <sys/stat.h>
inline int fsync(int fd) { return _commit(fd); }
inline struct tm *gmtime_r(const time_t *t, struct tm *out) { return gmtime_s(out, t) ? nullptr : out; }
inline void *memalign(size_t, size_t size) { return malloc(size); }  // (what is freed with free; the console's services want whole pages, nothing does here)
void *desktop_code_memory(size_t size);  // to be written and run (module_win.cpp); never given back
struct mallinfo_t { size_t arena, uordblks, fordblks; };
inline mallinfo_t mallinfo() { return {}; }
#endif
#endif
