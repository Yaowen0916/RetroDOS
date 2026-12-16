@echo off
REM Build RetroClab98.exe (native Win32 menu, no Python).
REM Requires zig on PATH (https://ziglang.org) or adapt to MSVC/MinGW.
zig c++ -target x86_64-windows-gnu -O2 -Wl,--subsystem,windows -o RetroClab98.exe RetroClab98.cpp -lgdiplus -lgdi32 -luser32 -lkernel32
