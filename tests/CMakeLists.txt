# The suites are white-box: they include the private headers beside the sources.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../include)

# ==================================================================================================
# Tests
#
# Each test is a standalone executable named tests_<Thing>, registered with CTest.
# ==================================================================================================
add_executable(tests_AudioSession tests_AudioSession.cpp)
target_link_libraries(tests_AudioSession PRIVATE coral-audio)

add_executable(tests_AudioConverter tests_AudioConverter.cpp)
target_link_libraries(tests_AudioConverter PRIVATE coral-audio)

add_executable(test_AudioThreadPriority test_AudioThreadPriority.cpp)
target_link_libraries(test_AudioThreadPriority PRIVATE coral-audio coral-core)

# The graph tests render in the manual rendering modes, so they need no audio endpoint
# and can run anywhere. They include the private graph headers, which this directory
# inherits through the parent scope. The file playback test is skipped when the asset is
# not part of the checkout.
add_executable(tests_AudioEngine tests_AudioEngine.cpp)
target_link_libraries(tests_AudioEngine PRIVATE coral-audio)
target_compile_definitions(tests_AudioEngine PRIVATE CORAL_ASSETS_DIR="${CORAL_TEST_DATA_DIR}")

add_executable(tests_AudioPlaybackCoordinator tests_AudioPlaybackCoordinator.cpp)
target_link_libraries(tests_AudioPlaybackCoordinator PRIVATE coral-audio)

# The player and the recorder drive the real endpoints and the file system, so every section
# of their test is skipped when the endpoint it needs is unavailable.
add_executable(tests_AudioPlayerRecorder tests_AudioPlayerRecorder.cpp)
target_link_libraries(tests_AudioPlayerRecorder PRIVATE coral-audio)
target_compile_definitions(tests_AudioPlayerRecorder PRIVATE CORAL_ASSETS_DIR="${CORAL_TEST_DATA_DIR}")

add_test(NAME tests_AudioSession COMMAND tests_AudioSession)
add_test(NAME tests_AudioConverter COMMAND tests_AudioConverter)
add_test(NAME test_AudioThreadPriority COMMAND test_AudioThreadPriority)
add_test(NAME tests_AudioEngine COMMAND tests_AudioEngine)
add_test(NAME tests_AudioPlaybackCoordinator COMMAND tests_AudioPlaybackCoordinator)
add_test(NAME tests_AudioPlayerRecorder COMMAND tests_AudioPlayerRecorder)

# The WASAPI stream is the Windows implementation of AudioStream, so the test that
# drives it against the real endpoints only exists there.
if (WIN32)
  add_executable(tests_AudioStreamWasapi tests_AudioStreamWasapi.cpp)
  target_link_libraries(tests_AudioStreamWasapi PRIVATE coral-audio)
  add_test(NAME tests_AudioStreamWasapi COMMAND tests_AudioStreamWasapi)

  # The WASAPI session backend: the mapping and lifecycle sections run everywhere; the
  # default-endpoint, coordinator and exclusive-mode sections are opt-in through environment
  # variables. The coordinator section drives the real engine, so the target links `audio`.
  add_executable(tests_AudioSessionWin32 tests_AudioSessionWin32.cpp)
  target_link_libraries(tests_AudioSessionWin32 PRIVATE coral-audio)
  add_test(NAME tests_AudioSessionWin32 COMMAND tests_AudioSessionWin32)
endif ()

# The ALSA stream is the Linux implementation. A machine without a PCM skips the
# test; CORAL_ALSA_DEVICE=null runs it against ALSA's null plugin.
if (LINUX)
  add_executable(tests_AudioStreamAlsa tests_AudioStreamAlsa.cpp)
  target_link_libraries(tests_AudioStreamAlsa PRIVATE coral-audio)
  add_test(NAME tests_AudioStreamAlsa COMMAND tests_AudioStreamAlsa)

  # The ALSA route backend. The test runs against the host's PCM hints without opening a device.
  add_executable(tests_AudioSessionLinux tests_AudioSessionLinux.cpp)
  target_link_libraries(tests_AudioSessionLinux PRIVATE coral-audio)
  add_test(NAME tests_AudioSessionLinux COMMAND tests_AudioSessionLinux)
endif ()

# The Core Audio stream is the macOS implementation. A Mac without an output or an input
# device skips the corresponding sections; CORAL_COREAUDIO_DEVICE selects another device.
if (APPLE)
  add_executable(tests_AudioStreamCoreAudio tests_AudioStreamCoreAudio.cpp)
  target_link_libraries(tests_AudioStreamCoreAudio PRIVATE coral-audio)
  add_test(NAME tests_AudioStreamCoreAudio COMMAND tests_AudioStreamCoreAudio)
endif ()
