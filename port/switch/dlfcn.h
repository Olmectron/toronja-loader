// No dynamic loading in an NRO: code the recompiler missed can't be compiled on the spot, so these just fail (core.cpp logs the miss).
#pragma once
#define RTLD_NOW 2
struct Dl_info { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; };
inline void *dlopen(const char *, int) { return nullptr; }
inline void *dlsym(void *, const char *) { return nullptr; }
inline const char *dlerror() { return "no dynamic loading on the Switch"; }
inline int dladdr(const void *, Dl_info *) { return 0; }
