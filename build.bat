@echo off
setlocal EnableDelayedExpansion

set "ROOT=%~dp0"
set "BUILD=%ROOT%build"
set "MODSRC=%ROOT%ue4ss\Mods\RuntimeAudioLoader"
set "DIST=%ROOT%dist\RuntimeAudioLoader"

if not exist "%BUILD%" mkdir "%BUILD%"
if not exist "%DIST%\Scripts" mkdir "%DIST%\Scripts"
if not exist "%DIST%\configs" mkdir "%DIST%\configs"

set "MSVC_CL=C:\Program Files (x86)\Microsoft Visual Studio 14.0\VC\bin\amd64\cl.exe"
set "MSVC_LINK=C:\Program Files (x86)\Microsoft Visual Studio 14.0\VC\bin\amd64\link.exe"
set "VC_INC=C:\Program Files (x86)\Microsoft Visual Studio 14.0\VC\include"
set "VC_LIB=C:\Program Files (x86)\Microsoft Visual Studio 14.0\VC\lib\amd64"

set "SDK_ROOT=C:\Program Files (x86)\Windows Kits\10"
set "SDK_VER="
if exist "%SDK_ROOT%\Lib\10.0.10240.0\um\x64\kernel32.lib" (
    if exist "%SDK_ROOT%\Include\10.0.10240.0\um\windows.h" (
        set "SDK_VER=10.0.10240.0"
    )
)
if "%SDK_VER%"=="" (
    for /f "delims=" %%V in ('dir /b /ad /on "%SDK_ROOT%\Lib" 2^>nul') do (
        if "!SDK_VER!"=="" (
            if exist "%SDK_ROOT%\Lib\%%V\um\x64\kernel32.lib" (
                if exist "%SDK_ROOT%\Include\%%V\um\windows.h" (
                    set "SDK_VER=%%V"
                )
            )
        )
    )
)

if not exist "%MSVC_CL%" (
    echo ERROR: MSVC x64 cl.exe not found at "%MSVC_CL%"
    exit /b 1
)
if "%SDK_VER%"=="" (
    echo ERROR: Windows 10 SDK x64 headers/libs not found under "%SDK_ROOT%"
    exit /b 1
)

set "SDK_RC=%SDK_ROOT%\bin\%SDK_VER%\x64\rc.exe"
if not exist "%SDK_RC%" set "SDK_RC=%SDK_ROOT%\bin\x64\rc.exe"
if not exist "%SDK_RC%" (
    echo ERROR: Windows 10 SDK x64 rc.exe not found under "%SDK_ROOT%\bin"
    exit /b 1
)

set "INCLUDE=%VC_INC%;%SDK_ROOT%\Include\%SDK_VER%\ucrt;%SDK_ROOT%\Include\%SDK_VER%\um;%SDK_ROOT%\Include\%SDK_VER%\shared"
set "LIB=%VC_LIB%;%SDK_ROOT%\Lib\%SDK_VER%\ucrt\x64;%SDK_ROOT%\Lib\%SDK_VER%\um\x64"

echo [1/3] Compiling RuntimeAudioLoader.dll [Post-Top Gun Version-Safe] (Windows SDK %SDK_VER%, static /MT)...
"%SDK_RC%" /nologo /fo "%BUILD%\version.res" "%ROOT%src\version.rc"
if errorlevel 1 exit /b 1

"%MSVC_CL%" /nologo /c /O2 /MT /W4 /WX /EHsc /GR- /GS /GF /Gy ^
    /DAC7_ENABLE_PORTABLE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS ^
    /Fo"%BUILD%\\" ^
    "%ROOT%src\dllmain.cpp"
if errorlevel 1 exit /b 1

"%MSVC_LINK%" /nologo /DLL /MACHINE:X64 /OPT:REF /OPT:ICF ^
    /DEF:"%ROOT%src\RuntimeAudioLoader.def" ^
    /OUT:"%DIST%\RuntimeAudioLoader.dll" ^
    /IMPLIB:"%BUILD%\RuntimeAudioLoader.lib" ^
    "%BUILD%\dllmain.obj" ^
    "%BUILD%\version.res" ^
    kernel32.lib
if errorlevel 1 exit /b 1

echo [2/3] Staging UE4SS mod files into dist\RuntimeAudioLoader\...
copy /y "%MODSRC%\enabled.txt" "%DIST%\enabled.txt" >nul
copy /y "%MODSRC%\RuntimeAudioLoader.ini" "%DIST%\RuntimeAudioLoader.ini" >nul
copy /y "%MODSRC%\RuntimeAudioLoader.txt" "%DIST%\RuntimeAudioLoader.txt" >nul
copy /y "%MODSRC%\Scripts\main.lua" "%DIST%\Scripts\main.lua" >nul
if exist "%MODSRC%\configs\*.ini" copy /y "%MODSRC%\configs\*.ini" "%DIST%\configs\" >nul

echo [3/3] Building and running offline unit and portable parity tests...
"%MSVC_CL%" /nologo /O2 /MT /W4 /WX /EHsc /GR- ^
    /DAC7_ENABLE_PORTABLE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS ^
    /Fo"%BUILD%\test_core.obj" /Fe"%BUILD%\test_core.exe" ^
    "%ROOT%tests\test_core.cpp" kernel32.lib
if errorlevel 1 exit /b 1

if "%~1"=="" (
    "%BUILD%\test_core.exe"
) else (
    "%BUILD%\test_core.exe" "%~1"
)
if errorlevel 1 exit /b 1

echo.
echo Build complete: "%DIST%"
echo Copy that folder to "<SteamLibrary>\steamapps\common\ACE COMBAT 7\ue4ss\Mods\RuntimeAudioLoader"
endlocal
