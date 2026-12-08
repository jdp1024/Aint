@echo off
setlocal
set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
  echo MSVC build tools not found
  exit /b 1
)
call "%VCVARS%" >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0.."
if not exist build\libain\static mkdir build\libain\static
if not exist build\libain\shared mkdir build\libain\shared
cl /nologo /W3 /O2 /arch:AVX2 /MD /Isrc /c /Fo:build\libain\static\ lib\libain.c lib\libain_archive.c src\codec.c src\thread.c src\archive.c src\garble.c src\fs.c
if errorlevel 1 exit /b 1
lib /nologo /OUT:build\libain\libain_static.lib build\libain\static\libain.obj build\libain\static\libain_archive.obj build\libain\static\codec.obj build\libain\static\thread.obj build\libain\static\archive.obj build\libain\static\garble.obj build\libain\static\fs.obj
if errorlevel 1 exit /b 1
cl /nologo /W3 /O2 /arch:AVX2 /MD /Isrc /LD /DLIBAIN_SHARED /DLIBAIN_BUILD /Fo:build\libain\shared\ /Fe:build\libain\libain.dll lib\libain.c lib\libain_archive.c src\codec.c src\thread.c src\archive.c src\garble.c src\fs.c /link /IMPLIB:build\libain\libain.lib
if errorlevel 1 exit /b 1
echo Built libain static and shared libraries.
