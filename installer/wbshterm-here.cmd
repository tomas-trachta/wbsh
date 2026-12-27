@echo off
rem Wrapper used by the "Open wbshterm here" Explorer context menu.
rem Explorer passes the target folder as %1; we chdir into it so the
rem terminal's shell starts there, then launch the window detached so
rem this console host closes immediately. -d says that the folder was asked
rem for, so that [tabs] reuse_window can put it into an open window.
if not "%~1"=="" cd /d "%~1"

start "" "%~dp0wbshterm.exe" -d .
