@echo off
rem RetroDOS platform-dir compat: forward to engines\legend.bat.
rem ASCII-only; quote each argument so spaces/CJK paths survive.
call "%~dp0..\legend.bat" "%~1" "%~2"
exit /b %ERRORLEVEL%
