@echo off
setlocal
set Path=%~d0\mingw64\bin;%Path%
gcc.exe aimtk-cli.c -o aimtk-cli.exe -municode -Os -Wall -Wextra -fno-ident ^
 -ladvapi32 -lkernel32 -Wl,--gc-sections,--nxcompat,--dynamicbase,--high-entropy-va -pie
set RESULT=%ERRORLEVEL%
endlocal & exit /b %RESULT%
