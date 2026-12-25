@echo off
rem Local Windows build without CMake -> dist\zappify-sources\{bin\64bit,data}
rem Needs Visual Studio 2022 (C++), OBS headers/libs in .deps (see README).
setlocal
cd /d "%~dp0"
rem Paths set by hand: vcvars64.bat fails silently when started from WSL
if not defined MSVC set "MSVC=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\14.43.34808"
if not defined SDKVER set "SDKVER=10.0.22621.0"
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "PATH=%MSVC%\bin\Hostx64\x64;%SDK%\bin\%SDKVER%\x64;%PATH%"
set "INCLUDE=%MSVC%\include;%SDK%\Include\%SDKVER%\ucrt;%SDK%\Include\%SDKVER%\um;%SDK%\Include\%SDKVER%\shared;%SDK%\Include\%SDKVER%\winrt"
set "LIB=%MSVC%\lib\x64;%SDK%\Lib\%SDKVER%\ucrt\x64;%SDK%\Lib\%SDKVER%\um\x64"
if not exist build mkdir build
powershell -NoProfile -Command "$b=Get-Content buildspec.json -Raw|ConvertFrom-Json; (Get-Content src\plugin-support.c.in -Raw).Replace('@CMAKE_PROJECT_NAME@',$b.name).Replace('@CMAKE_PROJECT_VERSION@',$b.version)|Set-Content build\plugin-support.c -Encoding ascii; $v=$b.version.Replace('.',','); $q=[char]34; Set-Content build\version.rc -Encoding ascii ('1 VERSIONINFO FILEVERSION '+$v+',0 PRODUCTVERSION '+$v+',0 { BLOCK '+$q+'StringFileInfo'+$q+' { BLOCK '+$q+'040904b0'+$q+' { VALUE '+$q+'ProductName'+$q+','+$q+$b.displayName+$q+' VALUE '+$q+'CompanyName'+$q+','+$q+$b.author+$q+' VALUE '+$q+'FileVersion'+$q+','+$q+$b.version+$q+' VALUE '+$q+'LegalCopyright'+$q+','+$q+'GPL-2.0-or-later'+$q+' } } BLOCK '+$q+'VarFileInfo'+$q+' { VALUE '+$q+'Translation'+$q+',0x409,1200 } }')" || exit /b 1
rc /nologo /fo build\version.res build\version.rc || exit /b 1
set "INC=/Isrc /I.deps\include /I.deps\include\obs /I.deps\obs-deps-2025-07-11-x64\include"
set "FLAGS=/nologo /c /O2 /MD /Zi /W3 /utf-8 /DNDEBUG /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /Fobuild\ /Fdbuild\zappify-sources.pdb"
cl %FLAGS% %INC% /std:c17 build\plugin-support.c || exit /b 1
cl %FLAGS% %INC% /std:c++17 /EHsc src\plugin-main.cpp src\layer-hub.cpp src\module-source.cpp src\color-keep-filter.cpp || exit /b 1
if not exist dist\zappify-sources\bin\64bit mkdir dist\zappify-sources\bin\64bit
link /nologo /DLL /DEBUG /OPT:REF /OPT:ICF /OUT:dist\zappify-sources\bin\64bit\zappify-sources.dll /PDB:build\zappify-sources.pdb /IMPLIB:build\zappify-sources.lib build\plugin-support.obj build\plugin-main.obj build\layer-hub.obj build\module-source.obj build\color-keep-filter.obj build\version.res .deps\lib\obs.lib .deps\lib\w32-pthreads.lib d3d11.lib dxgi.lib dxguid.lib user32.lib || exit /b 1
xcopy /e /i /y /q data dist\zappify-sources\data >nul
copy /y LICENSE dist\zappify-sources\LICENSE >nul
copy /y SOURCE.txt dist\zappify-sources\SOURCE.txt >nul
echo OK
