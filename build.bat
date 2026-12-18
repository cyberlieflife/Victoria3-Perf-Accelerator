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
if not exist "%OBJ%\zlib-legacy" mkdir "%OBJ%\zlib-legacy"

set "COMMON=src\common\win32_utils.cpp src\common\logger.cpp src\common\pe_image.cpp src\common\pattern_scan.cpp src\common\iat_hook.cpp"
set "MINHOOK=third_party\minhook\src\buffer.c third_party\minhook\src\hook.c third_party\minhook\src\trampoline.c third_party\minhook\src\hde\hde64.c"
set "MINHOOK_OBJ=%OBJ%\buffer.obj %OBJ%\hook.obj %OBJ%\trampoline.obj %OBJ%\hde64.obj"
set "ZLIB_DIR=third_party\zlib-ng"
set "ZLIB_SOURCES=%ZLIB_DIR%\adler32.c %ZLIB_DIR%\compress.c %ZLIB_DIR%\cpu_features.c %ZLIB_DIR%\crc32.c %ZLIB_DIR%\crc32_braid_comb.c %ZLIB_DIR%\deflate.c %ZLIB_DIR%\deflate_fast.c %ZLIB_DIR%\deflate_huff.c %ZLIB_DIR%\deflate_medium.c %ZLIB_DIR%\deflate_quick.c %ZLIB_DIR%\deflate_rle.c %ZLIB_DIR%\deflate_slow.c %ZLIB_DIR%\deflate_stored.c %ZLIB_DIR%\functable.c %ZLIB_DIR%\infback.c %ZLIB_DIR%\inflate.c %ZLIB_DIR%\inftrees.c %ZLIB_DIR%\insert_string.c %ZLIB_DIR%\insert_string_roll.c %ZLIB_DIR%\trees.c %ZLIB_DIR%\uncompr.c %ZLIB_DIR%\zutil.c %ZLIB_DIR%\arch\generic\adler32_c.c %ZLIB_DIR%\arch\generic\adler32_fold_c.c %ZLIB_DIR%\arch\generic\chunkset_c.c %ZLIB_DIR%\arch\generic\compare256_c.c %ZLIB_DIR%\arch\generic\crc32_braid_c.c %ZLIB_DIR%\arch\generic\crc32_fold_c.c %ZLIB_DIR%\arch\generic\crc32_chorba_c.c %ZLIB_DIR%\arch\generic\slide_hash_c.c %ZLIB_DIR%\arch\x86\x86_features.c %ZLIB_DIR%\arch\x86\chunkset_sse2.c %ZLIB_DIR%\arch\x86\chorba_sse2.c %ZLIB_DIR%\arch\x86\compare256_sse2.c %ZLIB_DIR%\arch\x86\slide_hash_sse2.c"
set "ZLIB_OBJ=%OBJ%\adler32.obj %OBJ%\compress.obj %OBJ%\cpu_features.obj %OBJ%\crc32.obj %OBJ%\crc32_braid_comb.obj %OBJ%\deflate.obj %OBJ%\deflate_fast.obj %OBJ%\deflate_huff.obj %OBJ%\deflate_medium.obj %OBJ%\deflate_quick.obj %OBJ%\deflate_rle.obj %OBJ%\deflate_slow.obj %OBJ%\deflate_stored.obj %OBJ%\functable.obj %OBJ%\infback.obj %OBJ%\inflate.obj %OBJ%\inftrees.obj %OBJ%\insert_string.obj %OBJ%\insert_string_roll.obj %OBJ%\trees.obj %OBJ%\uncompr.obj %OBJ%\zutil.obj %OBJ%\adler32_c.obj %OBJ%\adler32_fold_c.obj %OBJ%\chunkset_c.obj %OBJ%\compare256_c.obj %OBJ%\crc32_braid_c.obj %OBJ%\crc32_fold_c.obj %OBJ%\crc32_chorba_c.obj %OBJ%\slide_hash_c.obj %OBJ%\x86_features.obj %OBJ%\chunkset_sse2.obj %OBJ%\chorba_sse2.obj %OBJ%\compare256_sse2.obj %OBJ%\slide_hash_sse2.obj"
set "LEGACY_ZLIB_DIR=third_party\zlib-1.2.11"
set "LEGACY_ZLIB_SOURCES=%LEGACY_ZLIB_DIR%\adler32.c %LEGACY_ZLIB_DIR%\crc32.c %LEGACY_ZLIB_DIR%\deflate.c %LEGACY_ZLIB_DIR%\infback.c %LEGACY_ZLIB_DIR%\inffast.c %LEGACY_ZLIB_DIR%\inflate.c %LEGACY_ZLIB_DIR%\inftrees.c %LEGACY_ZLIB_DIR%\trees.c %LEGACY_ZLIB_DIR%\zutil.c"
set "LEGACY_ZLIB_OBJ=%OBJ%\zlib-legacy\adler32.obj %OBJ%\zlib-legacy\crc32.obj %OBJ%\zlib-legacy\deflate.obj %OBJ%\zlib-legacy\infback.obj %OBJ%\zlib-legacy\inffast.obj %OBJ%\zlib-legacy\inflate.obj %OBJ%\zlib-legacy\inftrees.obj %OBJ%\zlib-legacy\trees.obj %OBJ%\zlib-legacy\zutil.obj"
set "CXXFLAGS=/nologo /std:c++20 /EHsc /O2 /W4 /MT /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /D_WIN32_LEAN_AND_MEAN /I src"
set "HOOKFLAGS=/I third_party\minhook\include /I third_party\minhook\src"
set "ZLIBFLAGS=/I third_party\zlib-ng\generated /I third_party\zlib-ng"

echo [build] minhook
cl /nologo /O2 /W0 /MT /D_WIN32_WINNT=0x0A00 /D_WIN32_LEAN_AND_MEAN %HOOKFLAGS% /c /Fo"%OBJ%\\" %MINHOOK%
if errorlevel 1 exit /b 1

echo [build] zlib-ng
cl /nologo /O2 /W0 /MT /D_CRT_SECURE_NO_WARNINGS /D_CRT_NONSTDC_NO_DEPRECATE /DWITH_OPTIM /DWITH_ALL_FALLBACKS /DX86_FEATURES /DX86_SSE2 /I "%ZLIB_DIR%\generated" /I "%ZLIB_DIR%" /c /Fo"%OBJ%\\" %ZLIB_SOURCES%
if errorlevel 1 exit /b 1

echo [build] victoria3 module
cl %CXXFLAGS% %HOOKFLAGS% %ZLIBFLAGS% /Fo"%OBJ%\\" /LD src\plugin\plugin_main.cpp src\plugin\process_tune.cpp src\plugin\task_scheduler.cpp src\plugin\startup_vfs.cpp src\plugin\telemetry.cpp src\plugin\critical_section_tune.cpp src\plugin\simulation_compute.cpp src\plugin\simulation_sort.cpp src\common\cpu_topology.cpp src\common\function_hook.cpp src\vic3\zlib_resolver.cpp src\vic3\zlib_observe.cpp %COMMON% %MINHOOK_OBJ% %ZLIB_OBJ% /Fe"%OUT%\plugins\vic3_perf_accel.dll" /link /NOIMPLIB /NOEXP advapi32.lib psapi.lib shell32.lib ole32.lib winmm.lib user32.lib
if errorlevel 1 exit /b 1

echo [build] version proxy
cl %CXXFLAGS% /Fo"%OBJ%\\" /LD src\loader\version_proxy.cpp /Fe"%OUT%\version.dll" /link /DEF:src\loader\version_proxy.def /NOIMPLIB /NOEXP advapi32.lib
if errorlevel 1 exit /b 1

echo [build] probe
cl %CXXFLAGS% /Fo"%OBJ%\\" src\probe\probe_main.cpp src\common\win32_utils.cpp src\common\pe_image.cpp src\common\pattern_scan.cpp src\vic3\zlib_resolver.cpp /Fe"%OUT%\vic3_probe.exe" /link version.lib
if errorlevel 1 exit /b 1

echo [build] tests
cl /nologo /O2 /W0 /MT /D_CRT_SECURE_NO_WARNINGS /D_CRT_NONSTDC_NO_DEPRECATE /I "%LEGACY_ZLIB_DIR%" /c /Fo"%OBJ%\zlib-legacy\\" %LEGACY_ZLIB_SOURCES%
if errorlevel 1 exit /b 1
cl %CXXFLAGS% %HOOKFLAGS% %ZLIBFLAGS% /I "%LEGACY_ZLIB_DIR%" /DVIC3_PERF_TESTING /Fo"%OBJ%\\" src\tests\tests_main.cpp src\tests\zlib_legacy.cpp src\plugin\process_tune.cpp src\plugin\task_scheduler.cpp src\plugin\startup_vfs.cpp src\plugin\telemetry.cpp src\plugin\critical_section_tune.cpp src\plugin\simulation_compute.cpp src\plugin\simulation_sort.cpp src\common\iat_hook.cpp src\common\win32_utils.cpp src\vic3\zlib_resolver.cpp src\vic3\zlib_observe.cpp src\common\cpu_topology.cpp src\common\pe_image.cpp src\common\pattern_scan.cpp src\common\function_hook.cpp %MINHOOK_OBJ% %ZLIB_OBJ% %LEGACY_ZLIB_OBJ% /Fe"%OUT%\vic3_perf_tests.exe" /link /NOIMPLIB /NOEXP winmm.lib
if errorlevel 1 exit /b 1
cl %CXXFLAGS% %ZLIBFLAGS% /Fo"%OBJ%\\" src\tests\proxy_host.cpp src\common\win32_utils.cpp /Fe"%OUT%\victoria3.exe" /link version.lib
if errorlevel 1 exit /b 1

copy /Y config\vic3_perf_accel.ini "%OUT%\plugins\vic3_perf_accel.ini" >nul

echo [test] offline unit tests
"%OUT%\vic3_perf_tests.exe" || exit /b 1
if errorlevel 1 exit /b 1

echo [test] local Victoria 3 executable probe
"%OUT%\vic3_probe.exe" --exe "D:\Steam\steamapps\common\Victoria 3\binaries\victoria3.exe" --game-root "D:\Steam\steamapps\common\Victoria 3" --zlib || exit /b 1
if errorlevel 1 exit /b 1
"%OUT%\vic3_probe.exe" --exe "D:\Steam\steamapps\common\Victoria 3\binaries\victoria3.exe" --game-root "D:\Steam\steamapps\common\Victoria 3" --simulation || exit /b 1
if errorlevel 1 exit /b 1

echo [test] proxy host injection path
del /Q "%OUT%\plugins\vic3_perf_accel.log" 2>nul
"%OUT%\victoria3.exe" || exit /b 1
if errorlevel 1 exit /b 1

echo [ok] dist is ready in %OUT%
popd
endlocal
