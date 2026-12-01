# ==================================================================================================
# CoralAudio Android AudioSession demo
# ==================================================================================================
# Builds the native demo: the CoralAudio audio engine plays a looping AudioPlayerNode and the
# AudioSession listener pauses/ducks/resumes it. NDK 30 is pinned for reproducibility; the local
# CoralMedia patch replaces the floating-point std::from_chars use, so NDK 28.2 also builds.
# ==================================================================================================

cmake_minimum_required(VERSION 3.22)
project(CoralAudioAndroidDemo LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# app/src/main/cpp -> app/src/main -> app/src -> app -> android -> repository root
get_filename_component(CORALAUDIO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../.." ABSOLUTE)

set(CORALAUDIO_BUILD_AUDIO ON CACHE BOOL "Build the CoralAudio graph and stream backends" FORCE)
set(CORAL_BUILD_TESTS OFF CACHE BOOL "Build the CoralAudio tests" FORCE)

# CoralAudio is a subproject here, so its top-level third-party search does not run. Point the
# dependency graph at the same local tree the standalone build uses.
if (EXISTS "${CORALAUDIO_ROOT}/third_party/libz/coral/CMakeLists.txt")
  set(CORAL_SHARED_THIRD_PARTY_DIR "${CORALAUDIO_ROOT}/third_party" CACHE PATH "" FORCE)
endif ()

add_subdirectory("${CORALAUDIO_ROOT}" "${CMAKE_BINARY_DIR}/coral-audio")

add_library(native-lib SHARED native-lib.cpp)
target_link_libraries(native-lib PRIVATE audio audio-session log)
