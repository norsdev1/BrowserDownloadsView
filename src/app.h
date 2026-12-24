#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#define _UNICODE
#endif
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

// First NC fields are table columns; the rest are kept for search, copy and "open location".
enum Col { C_FILE, C_START, C_STATUS, C_STATE, C_BROWSER, C_URL, C_PAGE, NC, C_PATH = NC, C_PROFILE, C_USER, C_SOURCE, NT };
enum Source { SRC_HISTORY, SRC_RECOVERED, SRC_ZONE };

struct Item {
    std::wstring t[NT];
    std::wstring chain, referrer, extra;  // tooltip text
    int64_t startFt = 0;
    int exists = -1;  // -1 unknown, 0 not on disk, 1 on disk
    bool exe = false, archive = false;
    int source = SRC_HISTORY;
};

std::vector<Item> LoadAll();  // every user (the tool runs as administrator)
