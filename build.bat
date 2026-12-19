@echo off
setlocal
pushd "%~dp0"

set "ROOT=%CD%"
set "OUT=%ROOT%\dist"
set "OBJ=%ROOT%\build\obj"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo vswhere.exe not found
    exit /b 1
)

for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
if not defined VSDIR (
    echo Visual C++ tools not found
    exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1

if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OBJ%" mkdir "%OBJ%"
if not exist "%OUT%\plugins" mkdir "%OUT%\plugins"

set "COMMON=src\common\win32_utils.cpp src\common\logger.cpp src\common\pe_image.cpp src\common\pattern_scan.cpp src\common\iat_hook.cpp"
set "MINHOOK=third_party\minhook\src\buffer.c third_party\minhook\src\hook.c third_party\minhook\src\trampoline.c third_party\minhook\src\hde\hde64.c"
set "MINHOOK_OBJ=%OBJ%\buffer.obj %OBJ%\hook.obj %OBJ%\trampoline.obj %OBJ%\hde64.obj"
set "CXXFLAGS=/nologo /std:c++20 /EHsc /O2 /W4 /MT /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /D_WIN32_LEAN_AND_MEAN /I src"
set "HOOKFLAGS=/I third_party\minhook\include /I third_party\minhook\src"

echo [build] minhook
cl /nologo /O2 /W0 /MT /D_WIN32_WINNT=0x0A00 /D_WIN32_LEAN_AND_MEAN %HOOKFLAGS% /c /Fo"%OBJ%\\" %MINHOOK%
if errorlevel 1 exit /b 1

echo [build] victoria3 module
cl %CXXFLAGS% %HOOKFLAGS% /Fo"%OBJ%\\" /LD src\plugin\plugin_main.cpp src\plugin\process_tune.cpp src\plugin\task_scheduler.cpp src\plugin\startup_vfs.cpp src\plugin\telemetry.cpp src\plugin\critical_section_tune.cpp src\plugin\simulation_sort.cpp src\plugin\simulation_lookup.cpp src\plugin\frame_pacer.cpp src\common\cpu_topology.cpp src\common\function_hook.cpp %COMMON% %MINHOOK_OBJ% /Fe"%OUT%\plugins\vic3_perf_accel.dll" /link /NOIMPLIB /NOEXP advapi32.lib psapi.lib shell32.lib ole32.lib winmm.lib user32.lib
if errorlevel 1 exit /b 1

echo [build] version proxy
cl %CXXFLAGS% /Fo"%OBJ%\\" /LD src\loader\version_proxy.cpp /Fe"%OUT%\version.dll" /link /DEF:src\loader\version_proxy.def /NOIMPLIB /NOEXP advapi32.lib
if errorlevel 1 exit /b 1

echo [build] probe
cl %CXXFLAGS% /Fo"%OBJ%\\" src\probe\probe_main.cpp src\common\win32_utils.cpp src\common\pe_image.cpp src\common\pattern_scan.cpp /Fe"%OUT%\vic3_probe.exe" /link version.lib
if errorlevel 1 exit /b 1

echo [build] tests
cl %CXXFLAGS% %HOOKFLAGS% /DVIC3_PERF_TESTING /Fo"%OBJ%\\" src\tests\tests_main.cpp src\plugin\process_tune.cpp src\plugin\task_scheduler.cpp src\plugin\startup_vfs.cpp src\plugin\telemetry.cpp src\plugin\critical_section_tune.cpp src\plugin\simulation_sort.cpp src\plugin\simulation_lookup.cpp src\plugin\frame_pacer.cpp src\common\iat_hook.cpp src\common\win32_utils.cpp src\common\cpu_topology.cpp src\common\pe_image.cpp src\common\pattern_scan.cpp src\common\function_hook.cpp %MINHOOK_OBJ% /Fe"%OUT%\vic3_perf_tests.exe" /link /NOIMPLIB /NOEXP winmm.lib
if errorlevel 1 exit /b 1
cl %CXXFLAGS% /Fo"%OBJ%\\" src\tests\proxy_host.cpp src\common\win32_utils.cpp /Fe"%OUT%\victoria3.exe" /link version.lib
if errorlevel 1 exit /b 1

copy /Y config\vic3_perf_accel.ini "%OUT%\plugins\vic3_perf_accel.ini" >nul

echo [test] offline unit tests
"%OUT%\vic3_perf_tests.exe" || exit /b 1
if errorlevel 1 exit /b 1

echo [test] local Victoria 3 executable probe
"%OUT%\vic3_probe.exe" --exe "D:\Steam\steamapps\common\Victoria 3\binaries\victoria3.exe" --game-root "D:\Steam\steamapps\common\Victoria 3" --simulation || exit /b 1
if errorlevel 1 exit /b 1

echo [test] proxy host injection path
del /Q "%OUT%\plugins\vic3_perf_accel.log" 2>nul
"%OUT%\victoria3.exe" || exit /b 1
if errorlevel 1 exit /b 1

echo [ok] dist is ready in %OUT%
popd
endlocal
