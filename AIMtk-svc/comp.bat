set Path_prev=%Path%
set Path=%~d0\mingw64\bin
:: gcc.exe AIMtk-svc.c -S -o AIMtk-svc.s -mno-sse3 -municode -mwindows -s -Os -Wall -D_UCRT

windres.exe resource.rc "%TEMP%\resource.o"
gcc.exe AIMtk-svc.c "%TEMP%\resource.o" -o AIMtk-svc.exe -mno-sse3 -municode -mwindows -s -Os -Wall -D_UCRT -fno-ident^
 -nostdlib -lgcc -lkernel32 -lntdll -ladvapi32 -Wl,--gc-sections,--nxcompat,--dynamicbase,--high-entropy-va -pie -e wWinMain
del "%TEMP%\resource.o"
set Path=%Path_prev%
@if "%1"=="" pause