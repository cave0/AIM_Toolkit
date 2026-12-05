set Path_prev=%Path%
set Path=%~d0\mingw64\bin

windres.exe resource.rc "%TEMP%\resource.o"
gcc.exe RamDiskUI.c "%TEMP%\resource.o" -o RamDiskUI.exe -mno-sse3 -municode -s -Os -Wall -D_CRTBLD -fno-ident^
 -nostdlib -lgcc -lmsvcrt -lntdll -ladvapi32 -lkernel32 -lshell32 -luser32 -lcomdlg32 -lgdi32 -lcomctl32 -lshlwapi -lwtsapi32^
 -Wl,--nxcompat,--dynamicbase,--high-entropy-va -pie -e wWinMain
del "%TEMP%\resource.o"
set Path=%Path_prev%
pause