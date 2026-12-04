@echo off
setlocal
mkdir build 2>nul

g++ -std=c++20 -O3 -march=native -shared -DVTX_SIM_BUILD_DLL -Iengine engine\vtx_sim.cpp -static -o build\vtx_sim.dll
if errorlevel 1 exit /b 1

g++ -std=c++20 -O3 -march=native -Iengine engine\vtx_sim.cpp engine\vtx_cli.cpp -static -o build\vtx_cli.exe
if errorlevel 1 exit /b 1

g++ -std=c++20 -O3 -march=native -finput-charset=UTF-8 -fwide-exec-charset=UTF-16LE -municode -mwindows -Iengine app\main_win32.cpp engine\vtx_sim.cpp -lcomctl32 -lcomdlg32 -lgdi32 -luser32 -lwinmm -static -o build\AnalogFPV_Sim.exe
if errorlevel 1 exit /b 1

echo built ok in build\
