# The AirPlay receiver on the desktop (macOS or Linux, any byte order): app/airplay.cmake's libraries, a harness that
# runs the server and dumps what senders send, and crypto_check, which tests crypto_mbedtls.c against known answers.
#   cmake -S dev/airplay_test -B build/airplay_test && cmake --build build/airplay_test
cmake_minimum_required(VERSION 3.20)
project(airplay_test C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(TP "${ROOT}/third_party")
set(AIRPLAY_SRC "${ROOT}/app/src/airplay")

set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${TP}/mbedtls-xenon" mbedtls EXCLUDE_FROM_ALL)
find_package(Threads REQUIRED)

include("${ROOT}/app/airplay.cmake")
target_link_libraries(airplay_uxplay PUBLIC Threads::Threads)

add_executable(airplay_host host.c)
target_link_libraries(airplay_host airplay_uxplay)

add_executable(crypto_check crypto_check.c)
target_link_libraries(crypto_check airplay_uxplay)
