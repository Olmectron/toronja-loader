// The room on a folder's disk (platform_win.cpp)
#pragma once
struct statvfs {
    unsigned long long f_bavail, f_frsize;
};
int statvfs(const char *path, struct statvfs *v);
