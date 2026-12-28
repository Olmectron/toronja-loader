// A folder's files, with their names in UTF-8 whatever their length, and the kind of each (platform_win.cpp)
#pragma once
enum { DT_UNKNOWN = 0, DT_DIR = 4, DT_REG = 8 };
struct dirent {
    unsigned char d_type;
    char d_name[1024];
};
struct DIR;
DIR *opendir(const char *path);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);
