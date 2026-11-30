@echo off
rem Starts the game with the glitch diagnostics armed (idle until the other .bat files are used).
rem The game log goes to diagnose\rnc-pc.log.
set "HERE=%~dp0"
del "%HERE%capture.trigger" "%HERE%reload.trigger" 2>nul
> "%HERE%toggles.txt" echo 0
set "RNC_TOGGLE_FILE=%HERE%toggles.txt"
set "RNC_CAPTURE_TRIGGER=%HERE%capture.trigger"
set "RNC_CAPTURE_DIR=%HERE%captures"
set "RNC_RELOAD_TRIGGER=%HERE%reload.trigger"
rem Every routine event in the log too, not only faults and errors.
set "RNC_VERBOSE=1"
start "" /b "%HERE%..\rnc-pc.exe" %* > "%HERE%rnc-pc.log" 2>&1
