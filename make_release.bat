@for /f %%I in ('powershell get-date -format yyyyMMdd') do @set P=AIMtk%%I
md %P%
copy /y /b install.bat %P%

copy /y /b RamDiskUI\RamDiskUI.exe files
copy /y /b RamDyn\RamDyn.exe files
copy /y /b MountImg\MountImg.exe files
copy /y /b AIMtk-Dlg\AIMtk-Dlg.exe files
copy /y /b AIMtk-svc\AIMtk-svc.exe files
copy /y /b install\config.exe files
makecab /d DiskDirectoryTemplate=%P% /f cab.txt
"%ProgramW6432%\7-Zip\7z.exe" a AIMtk.zip %P% -mx=9

rd /s /q %P%
pause