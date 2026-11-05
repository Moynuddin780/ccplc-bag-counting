cmake_minimum_required(VERSION 3.16)
project(ccplc_backend VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(CCPLC_BUILD_TESTS "Build the unit tests" ON)
# DX-RT SDK location (include/ + lib/). Empty = system paths (/usr/local after DX-RT install.sh).
set(DXRT_ROOT "" CACHE PATH "DX-RT SDK root")

find_package(Threads REQUIRED)

# ---- logic that needs neither the NPU nor OpenCV: unit-testable anywhere ----
add_library(ccplc_logic STATIC
  src/camera_control.cpp
  src/config.cpp
  src/crypto.cpp
  src/file_util.cpp
  src/link_probe.cpp
  src/session_manager.cpp
  src/vessel_store.cpp
  src/yolo_decoder.cpp
  src/zone_counter.cpp
)
target_include_directories(ccplc_logic PUBLIC src third_party)
target_compile_options(ccplc_logic PRIVATE -Wall -Wextra)
target_link_libraries(ccplc_logic PUBLIC Threads::Threads)

# ---- server ----
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs videoio)
if(DXRT_ROOT)
  # Docker / staged SDK: use exactly these files, never a different system copy.
  find_library(DXRT_LIBRARY dxrt PATHS ${DXRT_ROOT}/lib NO_DEFAULT_PATH REQUIRED)
  find_path(DXRT_INCLUDE_DIR dxrt/dxrt_api.h PATHS ${DXRT_ROOT}/include NO_DEFAULT_PATH REQUIRED)
else()
  find_library(DXRT_LIBRARY dxrt REQUIRED)
  find_path(DXRT_INCLUDE_DIR dxrt/dxrt_api.h REQUIRED)
endif()
message(STATUS "DX-RT: ${DXRT_LIBRARY}")

# GPU video decoding (GStreamer + VA-API). Optional: without it every stream is decoded by FFmpeg.
find_package(PkgConfig)
if(PkgConfig_FOUND)
  pkg_check_modules(GST IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)
endif()

add_executable(ccplc_server
  src/main.cpp
  src/detector.cpp
  src/camera_source.cpp
  src/camera_manager.cpp
  src/http_server.cpp
  src/system_info.cpp
  src/host_monitor.cpp
)
target_include_directories(ccplc_server PRIVATE ${DXRT_INCLUDE_DIR} ${OpenCV_INCLUDE_DIRS})
target_compile_definitions(ccplc_server PRIVATE CCPLC_VERSION="${PROJECT_VERSION}")
target_compile_options(ccplc_server PRIVATE -Wall -Wextra)
target_link_libraries(ccplc_server PRIVATE ccplc_logic ${DXRT_LIBRARY} ${OpenCV_LIBS})
if(GST_FOUND)
  target_sources(ccplc_server PRIVATE src/gst_reader.cpp)
  target_compile_definitions(ccplc_server PRIVATE CCPLC_HAVE_GSTREAMER=1)
  target_link_libraries(ccplc_server PRIVATE PkgConfig::GST)
  message(STATUS "GStreamer ${GST_gstreamer-1.0_VERSION}: GPU decoding enabled")
else()
  message(STATUS "GStreamer dev files not found: CPU (FFmpeg) decoding only")
endif()
install(TARGETS ccplc_server RUNTIME DESTINATION bin)

if(CCPLC_BUILD_TESTS)
  enable_testing()
  add_executable(ccplc_tests tests/test_main.cpp)
  target_link_libraries(ccplc_tests PRIVATE ccplc_logic)
  add_test(NAME ccplc_tests COMMAND ccplc_tests)
endif()
