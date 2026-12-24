#!/bin/sh
# Linux'ta çapraz derleyiciyle exe derler. Dış kütüphane yok: sadece Windows'un kendi parçaları.
set -e
cd "$(dirname "$0")"
CXX=${CXX:-x86_64-w64-mingw32-g++}
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}
# önce okuyucu testleri (Linux)
python3 tests/make_samples.py /tmp/bdv_samples
g++ -O1 -std=c++17 -Wall -fsanitize=address,undefined -Isrc -o /tmp/bdv_selftest tests/selftest.cpp src/parse.cpp && /tmp/bdv_selftest /tmp/bdv_samples
mkdir -p build
$WINDRES res/app.rc -O coff -o build/res.o
$CXX -O2 -std=c++17 -municode -mwindows -static -s -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE -Wall src/main.cpp src/collect.cpp src/parse.cpp build/res.o \
  -ld2d1 -ldwrite -lwindowscodecs -lcomctl32 -lole32 -luuid -lshell32 -ldwmapi -lsecur32 -ladvapi32 -lgdi32 -o build/BrowserDownloadsView.exe
rm -f build/res.o
echo "build/BrowserDownloadsView.exe hazır"
