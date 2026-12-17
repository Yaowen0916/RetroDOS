@echo off
setlocal EnableExtensions
rem RetroDOS LEGEND (Jin Yong) engine launcher.
rem ASCII-only on purpose: cmd.exe parses .bat files in the system
rem codepage (cp950 here), so non-ASCII bytes in this file can break
rem parsing and log output.  Python is forced to UTF-8 below.
rem GUI contract: cmd /d /s /c ""legend.bat" "<gameDir>" "<overlay>""
rem working directory = engines\
set "PYTHONUTF8=1"
set "PYTHONIOENCODING=utf-8"
set "HERE=%~dp0"
set "ROOT=%~dp0.."
set "GAMEDIR=%~1"
set "OVERLAY=%~2"
if "%GAMEDIR%"=="" set "GAMEDIR=%ROOT%\GAME\dos\LEGEND"
if "%OVERLAY%"=="" set "OVERLAY=%ROOT%\saves\LEGEND"
if not exist "%GAMEDIR%\Z.DAT" (
  if exist "%ROOT%\GAME\LEGEND\Z.DAT" set "GAMEDIR=%ROOT%\GAME\LEGEND"
)
if not exist "%GAMEDIR%\Z.DAT" (
  echo [LEGEND] game file Z.DAT not found: "%GAMEDIR%\Z.DAT"
  echo Put your own LEGEND game files ^(with Z.DAT^) in GAME\dos\LEGEND\ and launch again.
  exit /b 2
)
if not exist "%HERE%legend\legend_hle.py" (
  echo [LEGEND] engine file missing: "%HERE%legend\legend_hle.py"
  echo Re-apply the latest RetroDOS cumulative update over the RetroDOS folder.
  exit /b 2
)
set "PY="
py -3 --version >nul 2>nul && set "PY=py -3"
if not defined PY (
  python --version >nul 2>nul && set "PY=python"
)
if not defined PY (
  echo [LEGEND] Python 3 not found, cannot start engine.
  echo Install Python 3 from python.org ^(with the py launcher^), then launch again.
  exit /b 3
)
%PY% -c "import unicorn, pygame, PIL" >nul 2>nul
if errorlevel 1 (
  echo [LEGEND] Python packages missing ^(unicorn / pygame-ce / pillow^), installing once...
  %PY% -m pip install --disable-pip-version-check unicorn pygame-ce pillow
  %PY% -c "import unicorn, pygame, PIL" >nul 2>nul
  if errorlevel 1 (
    echo [LEGEND] package install failed, engine not started.
    echo Run manually: %PY% -m pip install unicorn pygame-ce pillow
    exit /b 3
  )
)
if defined RETRODOS_MIDI_DEVICE (
  if /i not "%RETRODOS_MIDI_DEVICE%"=="None" set "LEGEND_MIDI_DEVICE=%RETRODOS_MIDI_DEVICE%"
)
if not defined LEGEND_MIDI_DEVICE set "LEGEND_MIDI_DEVICE=USB MIDI"
if not exist "%OVERLAY%" mkdir "%OVERLAY%"
echo [LEGEND] starting engine py=%PY% gameDir="%GAMEDIR%" overlay="%OVERLAY%" MIDI=%LEGEND_MIDI_DEVICE%
%PY% "%HERE%legend\legend_hle.py" --window --game-dir="%GAMEDIR%" --overlay="%OVERLAY%"
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" echo [LEGEND] engine exited, error code %RC%, see log above.
exit /b %RC%
