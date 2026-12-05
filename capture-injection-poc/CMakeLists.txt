cmake_minimum_required(VERSION 3.24)
project(CameraFrameCalibration LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "This example targets Windows only")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

include(FetchContent)
FetchContent_Declare(minhook

FetchContent_MakeAvailable(minhook)

add_library(HookCamera SHARED src/HookCamera/HookCamera.cpp)
target_include_directories(HookCamera PRIVATE include)
target_link_libraries(HookCamera PRIVATE minhook)
target_compile_definitions(HookCamera PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
set_target_properties(HookCamera PROPERTIES OUTPUT_NAME "HookCamera")
add_custom_command(TARGET HookCamera POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_SOURCE_DIR}/config/camera.ini"
          "$<TARGET_FILE_DIR:HookCamera>/camera.ini")

add_executable(Injector src/Injector/main.cpp)
target_compile_definitions(Injector PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

add_executable(CalibrationControl src/Control/main.cpp)
target_compile_definitions(CalibrationControl PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

add_executable(CameraTestTarget src/TestTarget/main.cpp)
target_include_directories(CameraTestTarget PRIVATE include)
target_compile_definitions(CameraTestTarget PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

# Direct, owner-process Media Foundation capture path. This does not inject into
# or alter another application; frames are processed by CameraCapture itself.
add_executable(CameraCapture src/CameraCapture/main.cpp)
target_compile_definitions(CameraCapture PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(CameraCapture PRIVATE mf mfplat mfreadwrite mfuuid ole32)
add_custom_command(TARGET CameraCapture POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_SOURCE_DIR}/config/preview.html"
          "$<TARGET_FILE_DIR:CameraCapture>/preview.html")

add_executable(CalibrationDashboard WIN32 src/Dashboard/main.cpp)
target_compile_definitions(CalibrationDashboard PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(CalibrationDashboard PRIVATE comdlg32 shell32 user32)
add_custom_command(TARGET CalibrationDashboard POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_SOURCE_DIR}/config/camera.ini"
          "$<TARGET_FILE_DIR:CalibrationDashboard>/camera.ini")

foreach(t HookCamera Injector CalibrationControl CameraTestTarget CameraCapture CalibrationDashboard)
  if(MSVC)
    target_compile_options(${t} PRIVATE /W4 /permissive- /EHsc)
  endif()
endforeach()
