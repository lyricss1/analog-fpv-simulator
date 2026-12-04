cmake_minimum_required(VERSION 3.20)
project(AnalogFPV_Sim LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(vtx_sim SHARED engine/vtx_sim.cpp)
target_compile_definitions(vtx_sim PRIVATE VTX_SIM_BUILD_DLL)
target_include_directories(vtx_sim PUBLIC engine)

add_executable(vtx_cli engine/vtx_sim.cpp engine/vtx_cli.cpp)
target_include_directories(vtx_cli PRIVATE engine)

if(WIN32)
    add_executable(AnalogFPV_Sim WIN32 app/main_win32.cpp engine/vtx_sim.cpp)
    target_include_directories(AnalogFPV_Sim PRIVATE engine)
    target_link_libraries(AnalogFPV_Sim PRIVATE comctl32 comdlg32 gdi32 user32 winmm)
    if(MINGW)
        target_link_options(AnalogFPV_Sim PRIVATE -static -municode)
        target_link_options(vtx_cli PRIVATE -static)
        target_link_options(vtx_sim PRIVATE -static)
    endif()
endif()
