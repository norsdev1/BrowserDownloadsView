// Parser self-test on generated samples: g++ -std=c++17 -I../src selftest.cpp ../src/parse.cpp
#include <cassert>
#include <cstdio>
#include <fstream>
#include <sstream>
#include "parse.h"
static std::string Load(const std::string& p) { std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }
int main(int argc, char** argv) {
    std::string dir = argv[1], err;
    auto c = ParseChromium(Load(dir + "/History"), Load(dir + "/History-journal"), "", err);
    int live = 0, del = 0, delUrl = 0;
    for (auto& d : c) { if (d.deleted) { del++; if (!d.url.empty()) delUrl++; } else live++; }
    printf("chromium live=%d deleted=%d deletedWithUrl=%d err=%s\n", live, del, delUrl, err.c_str());
    assert(live == 350);
    for (auto& d : c) if (!d.deleted) {
        assert(d.chain.size() == 2 && d.url.find("cdn.example/final/") != std::string::npos);
        assert(d.state == 1 && d.tabUrl.find("page.example") != std::string::npos && d.referrer.find("ref.example") != std::string::npos);
    }
    for (auto& d : c) if (d.deleted) assert(d.targetPath.find("file_3") != std::string::npos || d.targetPath.find("file_4") != std::string::npos);
    auto f = ParseFirefox(Load(dir + "/places.sqlite"), Load(dir + "/places.sqlite-wal"), err);
    printf("firefox n=%zu err=%s\n", f.size(), err.c_str());
    assert(f.size() == 1);
    printf("  %s | %s | %s | %s\n", f[0].targetPath.c_str(), f[0].url.c_str(), f[0].referrer.c_str(), f[0].stateText.c_str());
    assert(f[0].targetPath == "C:\\Users\\test\\Downloads\\setup x.exe" && f[0].referrer == "https://site.example/page" && f[0].stateText == "Complete");
    puts("OK");
}
