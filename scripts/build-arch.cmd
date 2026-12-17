@echo off
setlocal
rem Run each architecture in its own MSVC environment.
set "VS=%~1"
set "PLATFORM=%~2"
set "OUT=%~3"
set "JOBS=%~4"
set "DEPS=%~5"
if "%PLATFORM%"=="x64" (
    call "%VS%\VC\Auxiliary\Build\vcvars64.bat"
) else (
    call "%VS%\VC\Auxiliary\Build\vcvars32.bat"
)
if errorlevel 1 exit /b 1
set "TOOLS=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake"
set "PATH=%TOOLS%\CMake\bin;%TOOLS%\Ninja;%PATH%"
set "EXTRA="
if defined DEPS set EXTRA=-DFETCHCONTENT_FULLY_DISCONNECTED=ON "-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=%DEPS%\json" "-DFETCHCONTENT_SOURCE_DIR_ZLIB=%DEPS%\zlib" "-DFETCHCONTENT_SOURCE_DIR_MINIAUDIO=%DEPS%\miniaudio"
cmake -S "%~dp0.." -B "%OUT%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DVOICE_TSF_BUILD_UNIT_TESTS=ON %EXTRA%
if errorlevel 1 exit /b 1
set "TARGETS="
if "%PLATFORM%"=="x86" set "TARGETS=--target VoiceTsfTip VoiceTsfLoader VoiceTsfUpgradeTestDll VoiceTsfCrossArchTest"
cmake --build "%OUT%" --parallel %JOBS% %TARGETS%
exit /b %errorlevel%
