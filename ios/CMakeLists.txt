# ==================================================================================================
# CoralAudio iOS AudioSession demo
# ==================================================================================================
# A UIKit app that exercises the cross-platform AudioSession on the iOS simulator:
#
#   - activates the session with the playback category,
#   - plays a looping tone through CoralAudio's AudioEngine and the RemoteIO stream backend,
#   - pauses/ducks on an interruption and resumes only when the app decides to,
#   - exposes the simulator-only injection hooks for interruption, route and reset events,
#   - displays the events the C++ AudioSession listener receives.
#
# Configure from this directory with:
#
#   cmake -S ios -B build/ios -G Xcode \
#       -DCMAKE_SYSTEM_NAME=iOS \
#       -DCMAKE_OSX_SYSROOT=iphonesimulator \
#       -DCMAKE_OSX_ARCHITECTURES=arm64 \
#       -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0
#
# `ios/build-simulator.sh` wraps that command, boots a simulator and launches the app.
# ==================================================================================================

cmake_minimum_required(VERSION 3.19)
project(CoralAudioIOSDemo LANGUAGES CXX OBJCXX)

if (NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
  message(FATAL_ERROR
      "Configure the demo for iOS, for example:\n"
      "  cmake -S ios -B build/ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS "
      "-DCMAKE_OSX_SYSROOT=iphonesimulator -DCMAKE_OSX_ARCHITECTURES=arm64")
endif ()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CORALAUDIO_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")

# The iOS demo links the CoralAudio engine through the RemoteIO stream backend, so it exercises the
# same AudioEngine/AudioPlayerNode path as the desktop and Android demos.
set(CORALAUDIO_BUILD_AUDIO ON CACHE BOOL "Build the CoralAudio graph and stream backends" FORCE)
set(CORAL_BUILD_TESTS OFF CACHE BOOL "Build the CoralAudio tests" FORCE)

# CoralAudio is a subproject here, so its top-level third-party search does not run. Point the
# dependency graph at the same local tree the standalone build uses.
if (EXISTS "${CORALAUDIO_ROOT}/third_party/libz/coral/CMakeLists.txt")
  set(CORAL_SHARED_THIRD_PARTY_DIR "${CORALAUDIO_ROOT}/third_party" CACHE PATH "" FORCE)
endif ()

add_subdirectory("${CORALAUDIO_ROOT}" "${CMAKE_BINARY_DIR}/coral-audio")

add_executable(CoralAudioIOSDemo MACOSX_BUNDLE
    main.mm
    AppDelegate.mm
    SceneDelegate.mm
    ViewController.mm)

target_link_libraries(CoralAudioIOSDemo PRIVATE
    audio
    audio-session
    "-framework AudioToolbox"
    "-framework UIKit")

set_source_files_properties(main.mm AppDelegate.mm SceneDelegate.mm ViewController.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")

set_target_properties(CoralAudioIOSDemo PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_LIST_DIR}/Info.plist"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.coral.audio.sessiondemo"
    XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED "NO"
    XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY ""
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
    XCODE_ATTRIBUTE_INFOPLIST_KEY_UILaunchScreen_Generation "YES")
