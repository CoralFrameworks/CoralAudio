# ==================================================================================================
# CoralAudio
# ==================================================================================================
# The audio runtime framework: the audio graph, player/recorder, AudioUnit effects and audio file
# APIs. It is the counterpart of AVFAudio, not of the composition/export core in CoralCompose.
#
# The repository is both a standalone project and the source of the audio libraries an application
# links. The public headers live in coral/ at this root, the implementation in src/, the private
# headers in private/, and the bundled resampler in resampler/.
#
# CoralAudio depends on CoralCore and CoralMedia (codec, resampler and media data). CoralPlayback and
# CoralCompose both depend on CoralAudio; they remain independent of each other.

cmake_minimum_required(VERSION 3.19)
project(CoralAudio LANGUAGES CXX)

# CoralCore and CoralMedia contain Objective-C++ platform code on Apple, and the audio module may
# add more of it over time. The language has to be enabled here, before the dependencies are added,
# so a subproject's `enable_language(OBJCXX)` does not end up in a child directory scope only.
if (APPLE)
  enable_language(OBJCXX)
endif ()


# ==================================================================================================
# Build settings
# ==================================================================================================
# These settings apply to CoralAudio and, through directory scope, to the dependencies added below.
# The standalone examples project is the exception: it is the parent directory there, so it calls
# `coralaudio_apply_build_settings()` after adding this repository.
#
# Keep the block free of paths and third-party discovery: those are the concerns of the sections
# below, while this part is the C++ standard, the MSVC runtime and the warning baseline.
function(coralaudio_apply_build_settings)
  option(USE_STATIC_CRT "Link against the static runtime libraries." ON)

  if (MSVC)
    if (USE_STATIC_CRT)
      add_compile_options(
          $<$<CONFIG:>:/MT>
          $<$<CONFIG:Debug>:/MTd>
          $<$<CONFIG:Release>:/MT>
      )
    else ()
      add_compile_options(
          $<$<CONFIG:>:/MD>
          $<$<CONFIG:Debug>:/MDd>
          $<$<CONFIG:Release>:/MD>
      )
    endif ()
  endif ()

  if (WIN32)
    set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON PARENT_SCOPE)
  endif ()

  set(CMAKE_CXX_STANDARD 20 PARENT_SCOPE)
  set(CMAKE_CXX_STANDARD_REQUIRED ON PARENT_SCOPE)

  # Accumulate every platform addition locally and publish CMAKE_CXX_FLAGS once. A variable set with
  # PARENT_SCOPE is not updated in this scope, so reading CMAKE_CXX_FLAGS back after one of those calls
  # silently discarded the flags that had just been added.
  set(_coral_cxx_flags "${CMAKE_CXX_FLAGS}")

  if (MSVC)
    string(APPEND _coral_cxx_flags " /W0 /Zc:__cplusplus")
  else ()
    string(APPEND _coral_cxx_flags
        " -fstrict-aliasing -Wno-unknown-pragmas -Wno-unused-function -Wno-deprecated-declarations")
    if (APPLE)
      string(APPEND _coral_cxx_flags " -Wno-nullability-extension")
    endif ()
  endif ()

  if (WIN32)
    string(APPEND _coral_cxx_flags " -D_USE_MATH_DEFINES=1")
  endif ()

  set(CMAKE_CXX_FLAGS "${_coral_cxx_flags}" PARENT_SCOPE)
  if (APPLE)
    set(CMAKE_OBJCXX_FLAGS "${_coral_cxx_flags}" PARENT_SCOPE)
  endif ()
endfunction()

# `audio` is one target; this switch decides whether it is libcoral-audio.a or libcoral-audio.so
# (coral-audio.dll on Windows). A shared CoralAudio links the framework's static dependencies, so they
# have to be position independent as well; the setting is applied before they are added. The option has
# the same name, default and meaning in every Coral framework, and a top-level project sets it once.
option(CORAL_BUILD_LIBRARY_SHARED "Build the CoralAudio library as a shared library" OFF)

set(CORAL_AUDIO_LIBRARY_TYPE STATIC)
if (CORAL_BUILD_LIBRARY_SHARED)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(CORAL_AUDIO_LIBRARY_TYPE SHARED)
  if (MSVC)
    # One heap: with the static CRT every module gets its own, and a string built in the library and
    # destroyed in the program trips the debug heap.
    set(USE_STATIC_CRT OFF CACHE BOOL "Link against the static runtime libraries." FORCE)
    message(STATUS "CoralAudio: shared build; using the dynamic CRT (USE_STATIC_CRT forced OFF)")
  endif ()
  # The library lands in `lib`, the programs that link it in `bin`.
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
endif ()

coralaudio_apply_build_settings()

# Indicates whether CoralAudio is standalone project.
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(CORAL_AUDIO_TOP_LEVEL ON)
else ()
  set(CORAL_AUDIO_TOP_LEVEL OFF)
endif ()

if (CORAL_AUDIO_TOP_LEVEL)
  if (NOT DEFINED IS_HOST_PLATFORM)
    set(IS_HOST_PLATFORM TRUE)
  endif ()
  if (NOT DEFINED CORAL_BUILD_TESTS)
    set(CORAL_BUILD_TESTS ON CACHE BOOL "Build the CoralAudio tests")
  endif ()
  set(CORAL_AUDIO_BUILD_TESTS ON CACHE BOOL "Build the CoralAudio tests")
else ()
  if (NOT DEFINED CORAL_BUILD_TESTS)
    set(CORAL_BUILD_TESTS OFF CACHE BOOL "Build the CoralAudio tests")
  endif ()
  set(CORAL_AUDIO_BUILD_TESTS ${CORAL_BUILD_TESTS} CACHE BOOL "Build the CoralAudio tests")
endif ()
set(CORAL_BUILD_TESTS ${CORAL_AUDIO_BUILD_TESTS})
if (CORAL_BUILD_TESTS)
  enable_testing()
endif ()

if (CORAL_AUDIO_TOP_LEVEL)
  # Resolve the shared third-party tree. The first candidate that has the wrapper this configure
  # needs wins:
  #
  #   third_party/                      CoralAudio's own tree
  #   ../CoralCore/third_party          the sibling foundation checkout (local development)
  #   ../CoralMedia/third_party         the sibling media checkout (local development)
  #   external/Coral*/third_party       the copies a bootstrap checkout carries
  #   ../../third_party                 the application tree, two levels above frameworks/CoralAudio
  if (NOT DEFINED CORAL_SHARED_THIRD_PARTY_DIR)
    foreach (_coral_third_party_candidate
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
        "${CMAKE_CURRENT_SOURCE_DIR}/../CoralCore/third_party"
        "${CMAKE_CURRENT_SOURCE_DIR}/../CoralMedia/third_party"
        "${CMAKE_CURRENT_SOURCE_DIR}/external/CoralMedia/third_party"
        "${CMAKE_CURRENT_SOURCE_DIR}/external/CoralCore/third_party"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party")
      if (CORAL_BUILD_TESTS)
        set(_coral_third_party_probe "${_coral_third_party_candidate}/libgtest/coral/CMakeLists.txt")
      else ()
        set(_coral_third_party_probe "${_coral_third_party_candidate}/libz/coral/CMakeLists.txt")
      endif ()
      if (EXISTS "${_coral_third_party_probe}")
        set(CORAL_SHARED_THIRD_PARTY_DIR "${_coral_third_party_candidate}")
        break()
      endif ()
    endforeach ()
  endif ()
  if (DEFINED CORAL_SHARED_THIRD_PARTY_DIR)
    message(STATUS "CoralAudio third-party tree: ${CORAL_SHARED_THIRD_PARTY_DIR}")
  endif ()
  # GoogleTest is a test-only dependency: a checkout or IDE profile that did not initialize it still
  # has to be able to configure and build the library, so the tests are disabled with a warning
  # instead of stopping the configure. The cache value keeps the next configure trying again.
  if (CORAL_BUILD_TESTS AND NOT TARGET gtest)
    if (DEFINED CORAL_SHARED_THIRD_PARTY_DIR AND
        EXISTS "${CORAL_SHARED_THIRD_PARTY_DIR}/libgtest/coral/CMakeLists.txt")
      add_subdirectory("${CORAL_SHARED_THIRD_PARTY_DIR}/libgtest/coral" "${CMAKE_BINARY_DIR}/gtest")
    else ()
      message(WARNING
          "GoogleTest was not found, so the CoralAudio tests are disabled. Put libgtest in "
          "third_party/, the sibling ../CoralCore or ../CoralMedia tree, pass "
          "-DCORAL_SHARED_THIRD_PARTY_DIR=<third_party>, or configure with "
          "-DCORAL_BUILD_TESTS=OFF.")
      set(CORAL_AUDIO_BUILD_TESTS OFF)
      set(CORAL_BUILD_TESTS OFF)
    endif ()
  endif ()
  # The fixtures of a CoralAudio checkout live in assets/ at the root of the repository; an
  # application tree that carries CoralAudio under frameworks/ keeps them in assets/ two directories
  # above it. The suites skip a fixture that is not present, so neither layout is required.
  if (NOT DEFINED CORAL_TEST_DATA_DIR)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
      set(CORAL_TEST_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets")
    elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../assets")
      set(CORAL_TEST_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../assets")
    endif ()
  endif ()
  if (NOT TARGET z AND DEFINED CORAL_SHARED_THIRD_PARTY_DIR AND
      EXISTS "${CORAL_SHARED_THIRD_PARTY_DIR}/libz/coral/CMakeLists.txt")
    add_subdirectory("${CORAL_SHARED_THIRD_PARTY_DIR}/libz/coral" "${CMAKE_BINARY_DIR}/libz")
  endif ()
endif ()

# ==================================================================================================
# Dependencies
# ==================================================================================================
if (NOT TARGET coral-core AND NOT TARGET utils)
  if (DEFINED CORAL_CORE_DIR AND EXISTS "${CORAL_CORE_DIR}/CMakeLists.txt")
    add_subdirectory("${CORAL_CORE_DIR}" "${CMAKE_BINARY_DIR}/coral-core")
  elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../CoralCore/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../CoralCore" "${CMAKE_BINARY_DIR}/coral-core")
  elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/CoralCore/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/CoralCore" "${CMAKE_BINARY_DIR}/coral-core")
  else ()
    message(FATAL_ERROR
        "CoralAudio needs CoralCore. Run scripts/bootstrap.sh, keep a sibling ../CoralCore "
        "checkout, or pass -DCORAL_CORE_DIR=<path>.")
  endif ()
endif ()

if ((NOT TARGET coral-media AND NOT TARGET codec) OR (NOT TARGET coral-core AND NOT TARGET utils))
  if (DEFINED CORAL_MEDIA_DIR AND EXISTS "${CORAL_MEDIA_DIR}/CMakeLists.txt")
    add_subdirectory("${CORAL_MEDIA_DIR}" "${CMAKE_BINARY_DIR}/coral-media")
  elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../CoralMedia/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../CoralMedia" "${CMAKE_BINARY_DIR}/coral-media")
  elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/CoralMedia/CMakeLists.txt")
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/CoralMedia" "${CMAKE_BINARY_DIR}/coral-media")
  else ()
    message(FATAL_ERROR
        "CoralAudio needs CoralMedia. Run scripts/bootstrap.sh, keep a sibling ../CoralMedia "
        "checkout, or pass -DCORAL_MEDIA_DIR=<path>.")
  endif ()
endif ()

if (NOT TARGET sonic AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sonic/coral/CMakeLists.txt")
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/sonic/coral" "${CMAKE_BINARY_DIR}/sonic")
endif ()

# ==================================================================================================
# AudioSession
# ==================================================================================================
# The session layer is independent of the graph, so the mobile demos can build it without the
# platform stream backends of the audio library. It is also linked into `audio` below.
set(CORAL_AUDIO_PUBLIC_HDR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/include)
set(CORAL_AUDIO_SESSION_TARGET audio-session)
set(CORAL_AUDIO_SESSION_SRCS
    src/AudioSession.cpp
    private/audio/AudioSessionBackend.h
    include/coral/audio/AudioSession.h
)

if (CMAKE_SYSTEM_NAME STREQUAL "iOS")
  list(APPEND CORAL_AUDIO_SESSION_SRCS src/platform/darwin/AudioSessionDarwin.mm)
elseif (ANDROID)
  list(APPEND CORAL_AUDIO_SESSION_SRCS src/platform/android/AudioSessionAndroid.cpp)
elseif (WIN32)
  list(APPEND CORAL_AUDIO_SESSION_SRCS
      src/platform/win32/AudioSessionWin32.cpp
      src/platform/win32/AudioSessionWin32Events.h)
elseif (LINUX)
  # The ALSA PCM hint list is the only process-level route information desktop Linux exposes; the
  # backend watches the devices and reports route and endpoint-list changes.
  find_package(ALSA REQUIRED)
  list(APPEND CORAL_AUDIO_SESSION_SRCS src/platform/linux/AudioSessionLinux.cpp)
else ()
  list(APPEND CORAL_AUDIO_SESSION_SRCS src/platform/common/AudioSessionNull.cpp)
endif ()

add_library(${CORAL_AUDIO_SESSION_TARGET} OBJECT ${CORAL_AUDIO_SESSION_SRCS})
target_include_directories(${CORAL_AUDIO_SESSION_TARGET} PUBLIC ${CORAL_AUDIO_PUBLIC_HDR_DIR} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# AudioSession uses only public type declarations from codec/ and media/; the libraries themselves
# are not linked, so a mobile demo that only needs the session does not pull in the extractor and
# codecs. Their include directories are still part of the public header closure.
foreach (_coral_session_include_dep codec media)
  if (TARGET ${_coral_session_include_dep})
    get_target_property(_coral_session_include_dirs ${_coral_session_include_dep} INTERFACE_INCLUDE_DIRECTORIES)
    if (_coral_session_include_dirs)
      target_include_directories(${CORAL_AUDIO_SESSION_TARGET} PUBLIC ${_coral_session_include_dirs})
    endif ()
  endif ()
endforeach ()
target_link_libraries(${CORAL_AUDIO_SESSION_TARGET} PRIVATE minilog)
set_target_properties(${CORAL_AUDIO_SESSION_TARGET} PROPERTIES OUTPUT_NAME coral-audio-session)

if (CMAKE_SYSTEM_NAME STREQUAL "iOS")
  target_link_libraries(${CORAL_AUDIO_SESSION_TARGET} PRIVATE "-framework AVFoundation")
endif ()

if (ANDROID)
  target_link_libraries(${CORAL_AUDIO_SESSION_TARGET} PRIVATE log)
endif ()

if (WIN32)
  # The WASAPI session backend creates COM objects (MMDeviceEnumerator, IAudioSessionManager2) and
  # converts the endpoint property variants.
  target_link_libraries(${CORAL_AUDIO_SESSION_TARGET} PRIVATE ole32)
endif ()

if (LINUX)
  # The route backend enumerates and watches the ALSA PCM devices.
  if (TARGET ALSA::ALSA)
    target_link_libraries(${CORAL_AUDIO_SESSION_TARGET} PRIVATE ALSA::ALSA)
  else ()
    target_include_directories(${CORAL_AUDIO_SESSION_TARGET} PRIVATE ${ALSA_INCLUDE_DIRS})
    target_link_libraries(${CORAL_AUDIO_SESSION_TARGET} PRIVATE ${ALSA_LIBRARIES})
  endif ()
endif ()

# The public headers are included as <coral/audio/...>, so `coral/` is what goes under include/.
install(DIRECTORY ${CORAL_AUDIO_PUBLIC_HDR_DIR}/coral DESTINATION include)
# The session objects are merged into `coral-audio`; there is no archive of their own to install.

# ==================================================================================================
# CoralAudio library
# ==================================================================================================
# The target is named `audio`, which is what the rest of Coral links; the artifact is named
# `coral-audio` so the installed library is libcoral-audio.a or libcoral-audio.so.
add_subdirectory(resampler)

set(CORAL_AUDIO_TARGET coral-audio)

set(PUBLIC_HDRS
    include/coral/audio/AudioBuffer.h
    include/coral/audio/AudioChannelLayout.h
    include/coral/audio/AudioConnectionPoint.h
    include/coral/audio/AudioConverter.h
    include/coral/audio/AudioEngine.h
    include/coral/audio/AudioFifo.h
    include/coral/audio/AudioFile.h
    include/coral/audio/AudioFormat.h
    include/coral/audio/AudioIONode.h
    include/coral/audio/AudioMixerNode.h
    include/coral/audio/AudioMixing.h
    include/coral/audio/AudioNode.h
    include/coral/audio/AudioDevices.h
    include/coral/audio/AudioOutputSink.h
    include/coral/audio/AudioPlaybackCoordinator.h
    include/coral/audio/AudioPlayer.h
    include/coral/audio/AudioPlayerNode.h
    include/coral/audio/AudioRecorder.h
    include/coral/audio/AudioSinkNode.h
    include/coral/audio/AudioSourceNode.h
    include/coral/audio/AudioTime.h
    include/coral/audio/AudioTypes.h
    include/coral/audio/AudioUnit.h
    include/coral/audio/AudioUnitDelay.h
    include/coral/audio/AudioUnitDistortion.h
    include/coral/audio/AudioUnitEffect.h
    include/coral/audio/AudioUnitEqualizer.h
    include/coral/audio/AudioUnitReverb.h
    include/coral/audio/AudioUnitTimeEffect.h
    include/coral/audio/AudioUnitTimePitch.h
    include/coral/audio/AudioUnitVarispeed.h
    include/coral/audio/AudioUtils.h
    include/coral/audio/OpResult.h
    include/coral/audio/Resample.h
)

set(SRCS
    # common
    src/common/AudioConverter.cpp
    src/common/AudioStream.cpp
    src/common/AudioStreamBuilder.cpp
    src/common/AudioStreamFactory.cpp
    src/common/AudioThreadPriority.cpp
    src/common/AudioUtils.cpp
    src/common/ostream.cpp
    # details
    src/details/AudioFileBase.h
    src/details/AudioFileForReading.cpp
    src/details/AudioFileForReading.h
    src/details/AudioFileForWriting.cpp
    src/details/AudioFileForWriting.h
    src/details/AudioOutputSinkImpl.cpp
    src/details/AudioOutputSinkImpl.h
    src/details/AudioPlayerImpl.cpp
    src/details/AudioPlayerImpl.h
    src/details/AudioRecorderImpl.cpp
    src/details/AudioRecorderImpl.h
    src/details/SampleFormatConverter.cpp
    src/details/SampleFormatConverter.h
    # src
    src/AudioBuffer.cpp
    src/AudioConnectionPoint.cpp
    src/AudioEngine.cpp
    src/AudioPlaybackCoordinator.cpp
    src/AudioFifo.cpp
    src/AudioFile.cpp
    src/AudioFormat.cpp
    src/AudioIONode.cpp
    src/AudioMixerNode.cpp
    src/AudioMixing.cpp
    src/AudioNode.cpp
    src/AudioOutputSink.cpp
    src/AudioPlayer.cpp
    src/AudioPlayerNode.cpp
    src/AudioRecorder.cpp
    src/AudioSinkNode.cpp
    src/AudioSourceNode.cpp
    src/AudioUnit.cpp
    src/AudioUnitDelay.cpp
    src/AudioUnitDistortion.cpp
    src/AudioUnitEqualizer.cpp
    src/AudioUnitReverb.cpp
    src/AudioUnitTimePitch.cpp
    src/AudioUnitVarispeed.cpp
    src/GenericResample.cpp
    src/GenericResample.h
    src/Resample.cpp
)

set(PRIVATE_HDRS
    private/audio/AudioStream.h
    private/audio/AudioStreamBase.h
    private/audio/AudioStreamBuilder.h
    private/audio/AudioStreamCallback.h
    private/audio/AudioStreamFactory.h
    private/audio/AudioStreamTypes.h

    private/common/AudioRingBuffer.h
    private/common/AudioThreadPriority.h
)

# --------------------------------- graph implementation -------------------------------------
list(APPEND PRIVATE_HDRS
    private/graph/AudioEngineImpl.h
    private/graph/AudioGraphUtils.h
    private/graph/AudioInputNodeImpl.h
    private/graph/AudioMixerNodeImpl.h
    private/graph/AudioMixingUtils.h
    private/graph/AudioNodeImpl.h
    private/graph/AudioOutputNodeImpl.h
    private/graph/AudioPlayerNodeImpl.h
    private/graph/AudioSinkNodeImpl.h
    private/graph/AudioSourceNodeImpl.h
    private/graph/AudioUnitDelayImpl.h
    private/graph/AudioUnitDistortionImpl.h
    private/graph/AudioUnitEqualizerImpl.h
    private/graph/AudioUnitReverbImpl.h
    private/graph/AudioUnitTimePitchImpl.h
    private/graph/AudioUnitVarispeedImpl.h
)

list(APPEND SRCS
    src/graph/AudioEngineImpl.cpp
    src/graph/AudioGraphUtils.cpp
    src/graph/AudioInputNodeImpl.cpp
    src/graph/AudioMixerNodeImpl.cpp
    src/graph/AudioNodeImpl.cpp
    src/graph/AudioOutputNodeImpl.cpp
    src/graph/AudioPlayerNodeImpl.cpp
    src/graph/AudioSinkNodeImpl.cpp
    src/graph/AudioSourceNodeImpl.cpp
    src/graph/AudioUnitDelayImpl.cpp
    src/graph/AudioUnitDistortionImpl.cpp
    src/graph/AudioUnitEqualizerImpl.cpp
    src/graph/AudioUnitReverbImpl.cpp
    src/graph/AudioUnitTimePitchImpl.cpp
    src/graph/AudioUnitVarispeedImpl.cpp
)

# --------------------------------- flow graph implementation -------------------------------------

list(APPEND SRCS
    src/flowgraph/ChannelCountConverter.cpp
    src/flowgraph/ChannelCountConverter.h
    src/flowgraph/ClipToRange.cpp
    src/flowgraph/ClipToRange.h
    src/flowgraph/FlowGraphNode.cpp
    src/flowgraph/FlowGraphNode.h
    src/flowgraph/ManyToMultiConverter.cpp
    src/flowgraph/ManyToMultiConverter.h
    src/flowgraph/MonoToMultiConverter.cpp
    src/flowgraph/MonoToMultiConverter.h
    src/flowgraph/MultiToManyConverter.cpp
    src/flowgraph/MultiToManyConverter.h
    src/flowgraph/MultiToMonoConverter.cpp
    src/flowgraph/MultiToMonoConverter.h
    src/flowgraph/RampLinear.cpp
    src/flowgraph/RampLinear.h
    src/flowgraph/SampleRateConverter.cpp
    src/flowgraph/SampleRateConverter.h
    src/flowgraph/SinkFloat.cpp
    src/flowgraph/SinkFloat.h
    src/flowgraph/SinkInt16.cpp
    src/flowgraph/SinkInt16.h
    src/flowgraph/SinkInt24.cpp
    src/flowgraph/SinkInt24.h
    src/flowgraph/SinkInt32.cpp
    src/flowgraph/SinkInt32.h
    src/flowgraph/SourceFloat.cpp
    src/flowgraph/SourceFloat.h
    src/flowgraph/SourceInt16.cpp
    src/flowgraph/SourceInt16.h
    src/flowgraph/SourceInt24.cpp
    src/flowgraph/SourceInt24.h
    src/flowgraph/SourceInt32.cpp
    src/flowgraph/SourceInt32.h
)

# ==================================================================================================
# platform code sources
# ==================================================================================================

if (ANDROID)
  list(APPEND SRCS
      # AAudio implementation
      src/platform/android/aaudio/AAudioExtensions.h
      src/platform/android/aaudio/AAudioLoader.cpp
      src/platform/android/aaudio/AAudioLoader.h
      src/platform/android/aaudio/AudioStreamAAudio.cpp
      src/platform/android/aaudio/AudioStreamAAudio.h
      # fifo
      src/platform/android/fifo/FifoBuffer.cpp
      src/platform/android/fifo/FifoBuffer.h
      src/platform/android/fifo/FifoController.cpp
      src/platform/android/fifo/FifoController.h
      src/platform/android/fifo/FifoControllerBase.cpp
      src/platform/android/fifo/FifoControllerBase.h
      src/platform/android/fifo/FifoControllerIndirect.cpp
      src/platform/android/fifo/FifoControllerIndirect.h
      # opensles
      src/platform/android/opensles/AudioStreamBuffered.cpp
      src/platform/android/opensles/AudioStreamBuffered.h
      src/platform/android/opensles/AudioStreamInputOpenSLES.cpp
      src/platform/android/opensles/AudioStreamInputOpenSLES.h
      src/platform/android/opensles/AudioStreamOpenSLES.cpp
      src/platform/android/opensles/AudioStreamOpenSLES.h
      src/platform/android/opensles/AudioStreamOutputOpenSLES.cpp
      src/platform/android/opensles/AudioStreamOutputOpenSLES.h
      src/platform/android/opensles/EngineOpenSLES.cpp
      src/platform/android/opensles/EngineOpenSLES.h
      src/platform/android/opensles/OpenSLESUtilities.cpp
      src/platform/android/opensles/OpenSLESUtilities.h
      src/platform/android/opensles/OutputMixerOpenSLES.cpp
      src/platform/android/opensles/OutputMixerOpenSLES.h
      # android
      src/platform/android/AudioStreamAndroid.cpp
      src/platform/android/AudioStreamAndroid.h
      src/platform/android/AudioStreamBuilder.cpp
      src/platform/android/Definitions.h
      src/platform/android/MonotonicCounter.h
      src/platform/android/QuirksManager.cpp
      src/platform/android/QuirksManager.h
      src/platform/android/Utilities.cpp
      src/platform/android/Utilities.h
  )
endif ()

if (APPLE)
  # The builder is common API backed by a platform hook; the Windows, Linux and Android builders each
  # live next to their stream. macOS uses AUHAL; iOS uses RemoteIO.
  list(APPEND SRCS src/platform/darwin/AudioStreamBuilder.cpp)
  if (CMAKE_SYSTEM_NAME STREQUAL "iOS")
    list(APPEND SRCS
        src/platform/ios/AudioStreamIOS.cpp
        src/platform/ios/AudioStreamIOS.h
    )
  else ()
    list(APPEND SRCS
        src/platform/darwin/AudioStreamCoreAudio.cpp
        src/platform/darwin/AudioStreamCoreAudio.h
    )
  endif ()
endif ()

if (LINUX)
  # ALSA is the Linux audio device API. Its development package supplies <alsa/asoundlib.h> and the
  # unversioned libasound.so link name; the runtime package alone has neither. The check is here
  # rather than at the first source file so a missing package is a configure error that names it.
  find_package(ALSA REQUIRED)

  list(APPEND SRCS
      # The builder is common API backed by a platform hook; the Windows and Android builders live
      # next to their streams, so Linux needs its own as well.
      src/platform/linux/AudioStreamBuilder.cpp
      src/platform/linux/AudioStreamAlsa.cpp
      src/platform/linux/AudioStreamAlsa.h
      src/platform/linux/AudioDevicesLinux.cpp
  )
endif ()

if (WIN32)
  list(APPEND SRCS
      src/platform/win32/AudioStreamBuilder.cpp
      src/platform/win32/AudioStreamWasapi.cpp
      src/platform/win32/AudioStreamWasapi.h
      src/platform/win32/AudioDevicesWin32.cpp
  )
endif ()

if (APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
  # CoreAudio exposes the same endpoint list as WASAPI/ALSA; the stream builder selects a device by
  # its UID or name. AudioDevicesDarwin uses the macOS AudioObject API, which is absent from iOS.
  list(APPEND SRCS src/platform/darwin/AudioDevicesDarwin.cpp)
elseif (NOT WIN32 AND NOT LINUX)
  # A platform without a native endpoint enumerator keeps the default route.
  list(APPEND SRCS src/platform/common/AudioDevicesNull.cpp)
endif ()

if (CORAL_SUPPORTS_FFMPEG)
  list(APPEND SRCS
      src/FfmpegResample.cpp
      src/FfmpegResample.h
  )
endif ()

# ==================================================================================================
# Include and target definitions
# ==================================================================================================
include_directories(${CORAL_AUDIO_PUBLIC_HDR_DIR})
include_directories(src)

add_library(${CORAL_AUDIO_TARGET} ${CORAL_AUDIO_LIBRARY_TYPE} ${PUBLIC_HDRS} ${PRIVATE_HDRS} ${SRCS})
set_target_properties(${CORAL_AUDIO_TARGET} PROPERTIES OUTPUT_NAME coral-audio)

target_include_directories(${CORAL_AUDIO_TARGET} PUBLIC ${CORAL_AUDIO_PUBLIC_HDR_DIR} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# ==================================================================================================
# Dependencies
# ==================================================================================================
target_link_libraries(${CORAL_AUDIO_TARGET} PUBLIC coral-media)
target_link_libraries(${CORAL_AUDIO_TARGET} PUBLIC coral-core)
# (the event loop is part of coral-core)
target_link_libraries(${CORAL_AUDIO_TARGET} PRIVATE minilog)
target_link_libraries(${CORAL_AUDIO_TARGET} PRIVATE $<BUILD_INTERFACE:resampler>)
target_link_libraries(${CORAL_AUDIO_TARGET} PUBLIC sonic)
target_link_libraries(${CORAL_AUDIO_TARGET} PRIVATE $<BUILD_INTERFACE:${CORAL_AUDIO_SESSION_TARGET}>)

if (ANDROID)
  target_link_libraries(${CORAL_AUDIO_TARGET} PRIVATE OpenSLES)
endif ()

if (CORAL_SUPPORTS_FFMPEG)
  target_link_libraries(${CORAL_AUDIO_TARGET} PUBLIC ffcodec)
endif ()

if (APPLE)
  # AUHAL comes from AudioToolbox; the device and property queries come from CoreAudio. CoreFoundation
  # is used to read the CFString device name/UID that CORAL_COREAUDIO_DEVICE selects.
  target_link_libraries(${CORAL_AUDIO_TARGET} PRIVATE
      "-framework AudioToolbox"
      "-framework CoreAudio"
      "-framework CoreFoundation")
endif ()

if (WIN32)
  target_link_libraries(${CORAL_AUDIO_TARGET} PRIVATE avrt ole32)
endif ()

if (LINUX)
  if (TARGET ALSA::ALSA)
    target_link_libraries(${CORAL_AUDIO_TARGET} PRIVATE ALSA::ALSA)
  else ()
    # Older CMake releases that do not define the imported target still publish these variables.
    target_include_directories(${CORAL_AUDIO_TARGET} PRIVATE ${ALSA_INCLUDE_DIRS})
    target_link_libraries(${CORAL_AUDIO_TARGET} PRIVATE ${ALSA_LIBRARIES})
  endif ()
endif ()

# ==================================================================================================
# Installation
# ==================================================================================================
# The artifact keeps the `coral-audio` name, while the target stays `audio` for consumers that add
# this repository with add_subdirectory(). A shared build installs the import library next to the
# static libraries and the DLL under bin/.
install(TARGETS ${CORAL_AUDIO_TARGET}
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin)

# ==================================================================================================
# Unit Tests
# ==================================================================================================
if (CORAL_BUILD_TESTS)
  add_executable(gtest_${CORAL_AUDIO_TARGET}
      tests/gtest_audio.cpp
      tests/gtest_AudioBuffer.cpp
      tests/gtest_AudioRingBuffer.cpp
  )
  target_link_libraries(gtest_${CORAL_AUDIO_TARGET} PRIVATE ${CORAL_AUDIO_TARGET} gtest)
  # The suite is white-box: it includes the private headers that live beside the sources.
  target_include_directories(gtest_${CORAL_AUDIO_TARGET} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  set_target_properties(gtest_${CORAL_AUDIO_TARGET} PROPERTIES FOLDER Tests)

  add_subdirectory(tests)
endif ()

# ==================================================================================================
# Examples
# ==================================================================================================
# The demos are a separate project that can be configured on its own (`cmake -S examples ...`); they
# are built as part of this repository only when it is the top-level project. An application that
# adds CoralAudio as a submodule gets the libraries it links and no example executables.
if (CORAL_AUDIO_TOP_LEVEL)
  add_subdirectory(examples)
endif ()
