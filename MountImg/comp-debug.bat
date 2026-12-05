set Path_prev=%Path%
set Path=%~d0\mingw64\bin
:: gcc.exe MountImg.c -S -o MountImg.s -mno-sse3 -municode -s -Os -Wall -D_UCRT

windres.exe resource.rc "%TEMP%\resource.o"
gcc.exe MountImg.c "%TEMP%\resource.o" -o MountImg.exe -mno-sse3 -municode -s -Os -Wall -D_UCRT -fno-ident^
 -nostdlib -lmsvcrt -ladvapi32 -lkernel32 -lshell32 -luser32 -lcomdlg32 -lshlwapi -lwtsapi32^
 -Wl,--nxcompat,--dynamicbase,--high-entropy-va -pie -e wWinMain
del "%TEMP%\resource.o"
set Path=%Path_prev%
@if "%1"=="" pause
