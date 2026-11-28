# The app's stream code on Linux, against tests/stream's Sunshine: the same sources as app/CMakeLists.txt, with
# tests/pc/console.c in place of the console (xsdk's own headers, its calls done by the PC) and the system's curl in
# place of curl-xenon. Built inside tests/stream's client container (tests/stream.sh).
cmake_minimum_required(VERSION 3.25)
project(stream_test C)
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(TP "${ROOT}/third_party")
set(APP "${ROOT}/app")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-error")
set(FFMPEG_PREFIX "${FFMPEG_PREFIX}" CACHE PATH "FFmpeg with the project's patch, built for this machine")

set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${TP}/mbedtls-xenon" mbedtls EXCLUDE_FROM_ALL)
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

set(EXPAT_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(EXPAT_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(EXPAT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(EXPAT_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(EXPAT_BUILD_PKGCONFIG OFF CACHE BOOL "" FORCE)
set(EXPAT_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(EXPAT_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory("${TP}/expat/expat" expat EXCLUDE_FROM_ALL)

set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory("${TP}/opus" opus EXCLUDE_FROM_ALL)

# Static, as on the console: a shared one carries its own copy of Mbed TLS, which the program's then collides with.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(USE_MBEDTLS ON CACHE BOOL "" FORCE)
add_subdirectory("${TP}/moonlight-tv/core/moonlight-common-c" moonlight-common-c EXCLUDE_FROM_ALL)
# As the app asks it (app/CMakeLists.txt), less what only the console's network needs.
target_compile_definitions(moonlight-common-c PRIVATE LC_NO_QOS_TAGGING)

set(GS "${TP}/moonlight-tv/core/libgamestream")
add_library(gamestream STATIC ${GS}/src/client.c ${GS}/src/http.c ${GS}/src/mkcert.c ${GS}/src/xml.c ${GS}/src/conf.c
  ${GS}/src/set_error.c "${APP}/compat/commons.c")
set_target_properties(gamestream PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
target_include_directories(gamestream PUBLIC ${GS}/libgamestream "${APP}/compat")
target_include_directories(gamestream PRIVATE "${TP}/moonlight-tv/core/moonlight-common-c/src")
target_link_libraries(gamestream PUBLIC moonlight-common-c CURL::libcurl expat mbedtls mbedx509 mbedcrypto)

add_executable(stream_test stream_test.c "${ROOT}/tests/pc/console.c"
  "${APP}/src/stream/session.c" "${APP}/src/stream/video.c" "${APP}/src/stream/audio.c" "${APP}/src/stream/input.c"
  "${APP}/src/stream/rumble.c" "${APP}/src/platform/placement.c" "${APP}/src/platform/netfix.c"
  "${APP}/src/host/wol.c" "${APP}/src/core/config.c" "${APP}/src/core/diag.c" "${APP}/src/core/logbuf.c" "${APP}/src/core/callcount.c")
set_target_properties(stream_test PROPERTIES C_STANDARD 17 C_EXTENSIONS ON)
target_compile_options(stream_test PRIVATE -O2 -Wall -Wno-unused-parameter)
target_include_directories(stream_test PRIVATE "${APP}/src" "${TP}/xsdk/include" "${ROOT}/tests/pc" "${ROOT}/tests"
  "${FFMPEG_PREFIX}/include" "${TP}/moonlight-tv/core/moonlight-common-c/src")
# The same wrapped calls as the app's (app/CMakeLists.txt): placement.c, netfix.c and logbuf.c sit in between.
target_link_options(stream_test PRIVATE -Wl,--wrap=pthread_create -Wl,--wrap=setsockopt -Wl,--wrap=recvfrom
  -Wl,--wrap=connect -Wl,--wrap=xsdk_log_write_bytes -Wl,--wrap=poll -Wl,--wrap=sendto -Wl,--wrap=send
  -Wl,--wrap=select -Wl,--wrap=recv)
target_link_libraries(stream_test PRIVATE gamestream moonlight-common-c opus "${FFMPEG_PREFIX}/lib/libavcodec.a"
  "${FFMPEG_PREFIX}/lib/libavutil.a" Threads::Threads m)
