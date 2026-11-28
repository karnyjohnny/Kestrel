@echo off
setlocal
cd /d "%~dp0"
if not exist "build\bin\n3350_h264_bench.exe" (
  echo Benchmark executable not found. Run build_mingw.bat first.
  exit /b 2
)
if "%~1"=="" (
  start "" /wait "build\bin\n3350_h264_bench.exe" --backend all --affinity both --pace 60 --log "%~dp0n3350_benchmark.log"
) else (
  start "" /wait "build\bin\n3350_h264_bench.exe" --file "%~1" --backend all --affinity both --pace 60 --log "%~dp0n3350_benchmark.log"
)
endlocal
