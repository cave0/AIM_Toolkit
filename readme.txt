These sources are compiled with MinGW-w64 16.0.1, available here: https://gcc-mcf.lhmouse.com/
https://gcc-mcf.lhmouse.com/mingw-w64-gcc-mcf_20260407_16.0.1_x64-msvcrt_b304836ad7043432a828f2e09e66bd9265097435.7z

Source files without copyright notice can be used without any restriction and are provided without any warranty.

The sources of the AIM driver are provided separately on GitHub by Olof Lagerkvist :
https://github.com/ArsenalRecon/Arsenal-Image-Mounter


Building a release requires the following steps:
- MinGW must be extracted in the root of the same drive of the sources. Otherwise, batch files must be adapted.
- comp_all.bat can be used to compile all the executables.
- The driver (https://github.com/ArsenalRecon/Arsenal-Image-Mounter/tree/master/DriverSetup) must be extracted in the "files\driver" folder.
- aim_cli.exe (https://github.com/ArsenalRecon/Arsenal-Image-Mounter/tree/master/Command%20line%20applications), aim_ll.exe and aimapi.dll (from the driver package) must be put in the "files" folder.
- Finally, make_release.bat can be used to produce the final install package. It assumes that the x64 version of 7-Zip is installed: https://www.7-zip.org/