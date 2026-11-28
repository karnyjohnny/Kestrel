@echo off
setlocal
cd /d "%~dp0"

rem Adjust these two paths to your local FFmpeg checkout/build.
set FFMPEG_SRC=C:\Users\Laptop\Desktop\KarnyNow\ffmpeg
set FFMPEG_BUILD=%FFMPEG_SRC%\build_goldmont

cmake -S . -B build -G "MinGW Makefiles" ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_CXX_COMPILER=g++ ^
  -DFFMPEG_INCLUDE_DIR="%FFMPEG_BUILD%\include" ^
  -DFFMPEG_BUILD_DIR="%FFMPEG_BUILD%" ^
  -DFFMPEG_EXTRA_LIBRARIES="ws2_32;bcrypt;secur32;crypt32;ole32;strmiids;uuid;z;bz2"
if errorlevel 1 exit /b 1

cmake --build build --parallel 2
if errorlevel 1 exit /b 1

echo.
echo Built: build\bin\n3350_h264_bench.exe
endlocal
