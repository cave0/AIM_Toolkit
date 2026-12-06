@for /f %%I in ('powershell get-date -format yyyyMMdd') do @set D=%%I
echo #define APP_VERSION "%D%">inc\build.h
echo #define APP_NUMBER %D%>>inc\build.h
cd AIMtk-Dlg
call comp.bat -
cd ..\AIMtk-svc
call comp.bat -
cd ..\AIMtk-cli
call comp.bat -
cd ..\install
call comp.bat -
cd ..\MountImg
call comp.bat -
cd ..\RamDiskUI
call comp.bat -
cd ..\RamDyn
call comp.bat -
cd ..
@pause