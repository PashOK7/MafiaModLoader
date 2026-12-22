@echo off
setlocal
rem Start the registered x64 port through the same verified launcher as the tests.
rem Only this child uses the default fast path. Keep the desktop settings intact.
set "MML_LOAD_INDEX="
set "MML_HF1_LOAD="
set "MML_HF1_TRACE="
set "MML_HF1_STATE="
set "MML_HF1_POSES="
set "background=false"
if /i "%~1"=="--background" set "background=true"
python -B "%~dp0mcp_call.py" game_launch "{\"game\":\"mafia-re-x64\",\"go\":\"menu\",\"profile\":4,\"background\":%background%,\"fullscreen\":false,\"wait_s\":65}"
if not errorlevel 1 exit /b 0
if "%background%"=="false" pause
exit /b 1
