@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul
if errorlevel 1 (
    echo ERROR: vcvarsall failed; the MSVC environment is not set up. 1>&2
    exit /b 1
)
if not exist build\build.ninja (
    cmake --preset default
    if errorlevel 1 exit /b 1
)
if "%~1"=="" (
    cmake --build build
) else (
    cmake --build build --target %*
)
