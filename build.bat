@echo off
rem RetroDOS build (zig + SDL3 Windows dev package)
set SDL3DIR=%~dp0..\sdl3-win\SDL3-3.2.10\x86_64-w64-mingw32
if not exist "%SDL3DIR%\include" set SDL3DIR=C:\sdl3-win\SDL3-3.2.10\x86_64-w64-mingw32
zig c++ -target x86_64-windows-gnu -std=c++17 -O2 -I"%SDL3DIR%\include" src\RetroDOS.cpp "%SDL3DIR%\lib\libSDL3.dll.a" -lgdiplus -lwinmm -Wl,--subsystem,windows -o RetroDOS.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DRICH2_SDL -I"%SDL3DIR%\include" engines-src\rich2\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\rich2.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DSWDA_SDL -I"%SDL3DIR%\include" engines-src\swda\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\swda.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DSWD2_SDL -I"%SDL3DIR%\include" engines-src\swd2\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\swd2.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DYMD_SDL -I"%SDL3DIR%\include" engines-src\ymd\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\ymd.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DPEVIL_SDL -I"%SDL3DIR%\include" engines-src\pevil\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\pevil.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DYMD_SDL -I"%SDL3DIR%\include" engines-src\eviland\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\eviland.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DDOR_SDL -I"%SDL3DIR%\include" engines-src\dor\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\dor.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DDFORCE_SDL -I"%SDL3DIR%\include" engines-src\dforce\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\dforce.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DMG1_SDL -I"%SDL3DIR%\include" engines-src\mg1\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\mg1.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DMG2_SDL -I"%SDL3DIR%\include" engines-src\mg2\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\mg2.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DDIF_SDL -I"%SDL3DIR%\include" engines-src\dif\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\dif.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DAIR_SDL -I"%SDL3DIR%\include" engines-src\air\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\air.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DDIF2_SDL -I"%SDL3DIR%\include" engines-src\dif2\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\dif2.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DPMS_SDL -I"%SDL3DIR%\include" engines-src\pms\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\pms.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DANGEL_SDL -I"%SDL3DIR%\include" engines-src\angel\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\angel.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DBATTLEEU_SDL -I"%SDL3DIR%\include" engines-src\battleeu\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\battleeu.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DFD_SDL -I"%SDL3DIR%\include" engines-src\fd\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\fd1.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DPAL_SDL -I"%SDL3DIR%\include" engines-src\pal\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\pal1.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DMAGIC_SDL -I"%SDL3DIR%\include" engines-src\magic\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\magic1.exe || goto :err
zig cc -target x86_64-windows-gnu -O2 -DMAGIC2_SDL -I"%SDL3DIR%\include" engines-src\magic2\runtime\*.c "%SDL3DIR%\lib\libSDL3.dll.a" -lwinmm -Wl,--subsystem,windows -o engines\magic2.exe || goto :err
echo Build done: RetroDOS.exe + engines\*.exe (copy SDL3.dll next to RetroDOS.exe and into engines\)
pause
exit /b 0
:err
echo BUILD FAILED
pause
exit /b 1
