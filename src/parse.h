// Turns browser history databases (raw bytes) into download records. No Windows APIs here.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct Download {
    int kind = 0;               // 0 = Chromium family, 1 = Firefox family
    bool deleted = false;       // carved from free space / journal, not in the live table
    std::string targetPath;
    std::string url;            // final URL the file came from
    std::vector<std::string> chain;  // every URL in the redirect chain, first to last
    std::string tabUrl, referrer, mime, guid;
    int64_t start = 0;          // FILETIME ticks (100 ns since 1601 UTC), 0 = unknown
    int state = -1, danger = -1, interrupt = -1;
    std::string stateText;      // already-mapped state (Firefox) or empty
};

// db = main file; journal / wal = the "-journal" / "-wal" files next to it (may be empty).
std::vector<Download> ParseChromium(const std::string& db, const std::string& journal, const std::string& wal, std::string& err);
std::vector<Download> ParseFirefox(const std::string& db, const std::string& wal, std::string& err);

const char* ChromiumStateName(int s);
const char* ChromiumDangerName(int d);
const char* ChromiumInterruptName(int r);
