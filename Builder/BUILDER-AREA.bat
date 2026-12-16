@echo off
rem RetroDOS F4 Builder Area (console fallback; GUI F4 is the main page).
rem Drag game folders / zip / images / ROMs / fonts onto this file:
rem they are copied into ..\input, classified, then you confirm.
rem ASCII only to avoid Big5 mojibake. Your own legally obtained files only.
cd /d "%~dp0"
if "%~1"=="" (
  echo Press F4 in RetroDOS and drop files into the Builder Area,
  echo or drag files onto this bat. Input copies are deleted after import.
  pause
  exit /b 0
)
py -3 builder_area.py --stage %*
if errorlevel 1 python builder_area.py --stage %*
type status.txt
set /p OK=Confirm build? Type Y then Enter:
if /i not "%OK%"=="Y" (
  py -3 builder_area.py --close
  pause
  exit /b 0
)
py -3 builder_area.py --confirm
py -3 builder_area.py --close
type status.txt
pause
