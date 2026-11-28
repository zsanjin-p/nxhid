#pragma once
#include <stdbool.h>

#define SETTINGS_PATH "sdmc:/switch/nxhid-kvm/settings.txt"

typedef struct {
    bool web;
} Settings;

// Defaults (web UI on) for anything missing or unreadable.
Settings settings_load(const char *path);
// Creates the parent directory if needed.
bool settings_save(const char *path, const Settings *settings);
