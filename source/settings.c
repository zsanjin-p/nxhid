#include "settings.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

Settings settings_load(const char *path) {
    Settings settings = {.web = true};
    FILE *file = fopen(path, "r");
    if (!file) return settings;
    char line[64];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, "web=0")) settings.web = false;
        else if (!strcmp(line, "web=1")) settings.web = true;
    }
    fclose(file);
    return settings;
}

bool settings_save(const char *path, const Settings *settings) {
    char directory[256];
    const char *slash = strrchr(path, '/');
    if (slash && (size_t)(slash - path) < sizeof(directory)) {
        memcpy(directory, path, (size_t)(slash - path));
        directory[slash - path] = 0;
        if (mkdir(directory, 0777) != 0 && errno != EEXIST) return false;
    }
    FILE *file = fopen(path, "w");
    if (!file) return false;
    bool ok = fprintf(file, "web=%d\n", settings->web ? 1 : 0) > 0;
    return fclose(file) == 0 && ok;
}
