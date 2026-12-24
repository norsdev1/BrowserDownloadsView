@echo off
rem Visual Studio ile derleme ("x64 Native Tools Command Prompt" içinden). Çıktı: build\BrowserDownloadsView.exe
if not exist build mkdir build
rc /nologo /fo build\res.res res\app.rc || exit /b 1
cl /nologo /std:c++17 /O2 /MT /EHsc /utf-8 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 src\main.cpp src\collect.cpp src\parse.cpp build\res.res ^
  /Fo:build\ /Fe:build\BrowserDownloadsView.exe /link /SUBSYSTEM:WINDOWS ^
  d2d1.lib dwrite.lib windowscodecs.lib comctl32.lib ole32.lib uuid.lib shell32.lib dwmapi.lib secur32.lib advapi32.lib gdi32.lib user32.lib
