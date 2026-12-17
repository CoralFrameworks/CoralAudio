# CoralAudio

The audio runtime framework. It plays and records audio, exposes a realtime node graph with the
`AVAudioEngine` shape, and implements the effect units (`AVAudioUnitDelay`, `AVAudioUnitReverb`,
`AVAudioUnitDistortion`, `AVAudioUnitEQ`, `AVAudioUnitTimePitch`, `AVAudioUnitVarispeed`) on top of
the public API. It is the counterpart of AVFAudio; composition and export live in CoralCompose.

CoralAudio depends on CoralCore (`core`, `event`, `utils`, `minilog`) and CoralMedia (`codec`,
`media`, `resampler`) for codecs, media data and sample-rate conversion.

## Layout

```
coral/audio/            public headers, the API a client includes (<coral/audio/...>)
private/audio/          AudioStream, AudioStreamBuilder and the callback interfaces
private/graph/          the node-graph implementation behind the public node classes
private/common/         AudioRingBuffer and AudioThreadPriority
resampler/              the bundled sample-rate converter
src/
  Audio*.cpp            the public classes (graph, player, recorder, file, format, units)
  common/               the platform-independent half of AudioStream
  details/              AudioPlayerImpl, AudioRecorderImpl, file reading/writing
  graph/                AudioEngineImpl and the node implementations
  flowgraph/            the internal render graph nodes
  platform/
    android/            AAudio, OpenSL ES
    darwin/             Core Audio (AUHAL, macOS) and AVAudioSession
    ios/                RemoteIO AudioStream
    linux/              ALSA
    win32/              WASAPI
tests/                  the tests, one executable per area plus the platform stream test
examples/               the standalone demo project (not built by a consumer)
scripts/                the bootstrap tools that fetch the dependency repositories
android/                AudioSession demo for Android devices
ios/                    AudioSession demo for the iOS simulator
assets/                 the fixtures of the tests and the demo
```

`AudioStream` is the platform boundary. The graph, the player and the recorder never touch a device
API; they go through `AudioStreamBuilder::openStream()`, which validates the request, creates the
platform stream and opens it. Every backend implements the same contract:

- one direction (`Render` or `Capture`) and either a data callback (the HAL thread calls
  `AudioStreamDataCallback::onAudioReady`) or a blocking ring buffer (`write()`/`read()`);
- the explicit state machine `Open -> Starting -> Started -> Pausing/Paused -> Stopping/Stopped`,
  with `Flushing`, `Closed` and `Disconnected` as the other states;
- format negotiation: the caller asks for a sample rate, channel count and sample format, and reads
  back what the device accepted through `getSampleRate()`, `getChannelCount()` and `getFormat()`;
- `getFramesRead()`/`getFramesWritten()`, `getTimestamp()`, `calculateLatencyMillis()`,
  `getXRunCount()` and the error-callback path.

The backends differ in how they own the device, not in that contract:

| Platform | Device API | IO ownership |
| --- | --- | --- |
| Android | AAudio, OpenSL ES fallback | AAudio callback / OpenSL ES buffer queue |
| macOS | Core Audio AUHAL | Core Audio HAL thread, one control thread for start/stop |
| Linux | ALSA | one worker thread owns the PCM |
| Windows | WASAPI | an `EventThread` pumps and applies commands |

## Building

CoralAudio supports two checkout layouts with the same CMake project:

**Repository checkout.** The dependency repositories are declared in `.gitmodules`. Fetch them once
with the bootstrap tool for the host:

```sh
# macOS / Linux
./scripts/bootstrap.sh
```

```powershell
# Windows PowerShell
.\scripts\bootstrap.ps1
```

The tool clones or fast-forwards every dependency into `external/` and `third_party/`, initializes
the nested Minilog, zlib and GoogleTest repositories, and is safe to rerun. It stops instead of
discarding local changes.

**Local development workspace.** `CoralCore` and `CoralMedia` are checked out as siblings, so a
change is committed in that repository and the next CoralAudio configure sees it:

```
CoralFrameworks/
  CoralAudio/
  CoralCore/
  CoralMedia/
  ...
```

No bootstrap step is needed in this layout. CMake prefers the sibling directories; the `external/`
paths remain the fallback for a repository checkout.

The repositories the bootstrap tool manages are:

| Path | Contents |
| --- | --- |
| `external/CoralCore` | `utils`, `core`, `event` and Minilog |
| `external/CoralMedia` | codec, media, extractor and muxer |
| `third_party/libz` | zlib, used by the CoralMedia codec |
| `third_party/libgtest` | GoogleTest for the test suites |
| `third_party/libyuv` | only used with `-DCORAL_SUPPORTS_FFMPEG=ON` |

`third_party/sonic` is vendored directly in this repository and needs no download.

Requirements: Git, CMake 3.19 or newer and a C++20 compiler. Linux also needs the ALSA development
package, macOS the Xcode command line tools, and Windows Visual Studio with the C++ workload.

The standalone build is three steps:

```sh
# 1. Configure the project
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release

# 2. Build the library, the tests and the demo
cmake --build build

# 3. Run the tests
ctest --test-dir build --output-on-failure
```

The demo is built with the project and can be run afterwards:

```sh
./build/examples/audio_engine_demo
```

On Windows, the same commands work from a Developer PowerShell for Visual Studio, or the generated
project can be opened in Visual Studio or CLion.

The CMake target is `audio` and the artifact is `coral-audio`: the default build produces
`libcoral-audio.a`, and `-DBUILD_SHARED_LIBS=ON` produces `libcoral-audio.so` (`.dylib` on macOS,
`coral-audio.dll` with an import library on Windows). `cmake --install` writes the library to `lib/`
(the DLL to `bin/`) and the public headers to `include/coral/audio/`, so a client compiles against
`<coral/audio/...>` with `include/` on its header path.

The configure locates the third-party tree itself, in this order, and uses the first candidate that
has the wrapper it needs:

1. `third_party/` — CoralAudio's own tree;
2. `../CoralCore/third_party` — the sibling foundation checkout;
3. `../CoralMedia/third_party` — the sibling media checkout;
4. `external/CoralMedia/third_party` and `external/CoralCore/third_party` — a bootstrap checkout;
5. `../../third_party` — the application tree, two levels above `frameworks/CoralAudio`.

`-DCORAL_SHARED_THIRD_PARTY_DIR=<directory>` overrides the search; the directory has to contain
`libgtest/coral` and `libz/coral`. `third_party/sonic` is vendored directly in the CoralAudio
repository.

CoralCore and CoralMedia are resolved from the sibling directories first, then from `external/`.
`-DCORAL_CORE_DIR` and `-DCORAL_MEDIA_DIR` point at another checkout when the workspace is arranged
differently.

When CoralAudio is added to an application as a subproject, the application provides CoralCore,
CoralMedia and the third-party targets first; the `NOT TARGET` guards in the root `CMakeLists.txt`
then skip the sibling checkouts and no dependency is configured twice.

### CLion and other IDEs

For a repository checkout, run the bootstrap tool once; for a sibling development workspace, open
the repository root in CLion as a CMake project; its bundled CMake and Ninja need no extra argument.
The configure reports the tree it picked:

```
-- CoralAudio third-party tree: /path/to/CoralAudio/third_party
```

If GoogleTest is missing, the configure does not stop: it prints a warning and builds the library
without the tests, so an incomplete IDE checkout can still be used. zlib is required to build the
codec module, so `third_party/libz` has to be present or `-DCORAL_SHARED_THIRD_PARTY_DIR` has to name
a tree that has it. Use `-DCORAL_BUILD_TESTS=OFF` in the CLion CMake profile when the tests are not
wanted at all.

## iOS

iOS uses `src/platform/ios/AudioStreamIOS`, a RemoteIO `AudioStream` backend, rather than the macOS
AUHAL class: RemoteIO is a different audio-unit subtype with no HAL device object. One process-wide
`RemoteIOUnitHost` owns a single unit and shares it between the input and output streams (element 1
and element 0), starting it on the first stream and stopping it on the last. The unit follows the
active `AVAudioSession` route, reports the route's sample rate/channel count, and CoralAudio's
converters adapt the graph to them. The render path is verified in the simulator; the capture path
is implemented but not yet exercised by the demo. `AVAudioSession` category, activation and
interruption/route policy remain in `AudioSession`.

`AVAudioEngine` is deliberately not used. macOS uses AUHAL instead of RemoteIO; one AUHAL unit can
carry both directions, but macOS supports separate input/output units, so `AudioStreamCoreAudio`
keeps one unit per stream. See [ios/README.md](ios/README.md).

## macOS

`AudioStreamCoreAudio` is the macOS backend. It uses one `kAudioUnitSubType_HALOutput` unit for both
directions:

- the unit's client side is set to the requested sample rate, channel count and PCM format, and
  Core Audio converts between that and the device format — including sample rate, so a 44.1 kHz
  file plays on a 48 kHz device without the device being reconfigured;
- callback mode runs the application callback directly on Core Audio's real-time HAL thread;
- blocking mode moves frames through the same `AudioRingBuffer` the other backends use;
- start/stop/reset are applied by a small control thread, because calling `AudioOutputUnitStop()`
  from inside the HAL callback can deadlock the HAL;
- a device-is-alive listener reports a removed device through the error callback;
- `CORAL_COREAUDIO_DEVICE=<name or UID>` selects a device instead of the system default.

The device buffer size is left at the value the system chose, so the stream does not change shared
device settings; the frames per burst it reports is that buffer size, and a larger
`FramesPerDataCallback` is split into one callback per buffer.

The platform stream test opens real devices and skips the sections a Mac cannot provide (a Mac mini
without an input device, for example):

```sh
./build/tests/tests_AudioStreamCoreAudio
CORAL_COREAUDIO_DEVICE="Mac mini Speakers" ./build/tests/tests_AudioStreamCoreAudio
```

## Examples

`examples/` is a separate project that links the framework through its public API. It is configured
on its own, or added by a top-level configure of this repository:

```sh
cmake -S examples -B build/examples -DCMAKE_BUILD_TYPE=Release
cmake --build build/examples
./build/examples/audio_engine_demo
```

The demo plays `assets/music/music.wav` from the repository root by default; pass a file and a
number of seconds to override both.

A project that consumes CoralAudio as a subproject does not get the example executable: the root
`CMakeLists.txt` adds `examples/` only when it is the top-level project.

See [examples/README.md](examples/README.md) for what the demo verifies.

## AudioSession

`coral/audio/AudioSession.h` is the cross-platform session layer. It owns the process-level policy
and event source that AVFAudio expresses through `AVAudioSession` and Android through
`AudioManager` audio focus:

- category/usage and activation;
- interruption began/ended (`Transient`, `TransientCanDuck`, `Permanent`);
- output route changes and session disconnects;
- default-endpoint changes on platforms that do not migrate streams themselves (Windows);
- media-services reset;
- a serialized listener dispatch; the platform notification is never forwarded to the audio render
  thread directly.

It deliberately does **not** decide when to resume. The application, or a playback coordinator on
top of it, calls `activate()` and restarts the engine/player only when the user and the platform
allow it. `AVAudioSession`'s `shouldResume` and Android's focus gain are hints, not commands.

The target `audio-session` builds independently of the graph and is linked into `audio`. The iOS
backend is `src/platform/darwin/AudioSessionDarwin.mm` (AVAudioSession); the Android backend is
`src/platform/android/AudioSessionAndroid.cpp` plus the Java bridge in the Android demo; the
Windows backend is `src/platform/win32/AudioSessionWin32.cpp` (WASAPI session and endpoint
notifications); the Linux backend is `src/platform/linux/AudioSessionLinux.cpp` (ALSA PCM route
and endpoint notifications). macOS uses the no-op backend in
`src/platform/common/AudioSessionNull.cpp`: it has no process-level focus API.

### Windows

Windows has no audio-focus request. Shared-mode applications mix, the system attenuates them for a
communication stream, and an exclusive-mode client can take an endpoint away. The backend observes
the notifications WASAPI exposes instead of requesting focus:

- `IAudioSessionEvents::OnSessionDisconnected`: endpoint removal, format change, WTS
  logoff/disconnect, audio-service shutdown and exclusive-mode override. Every reason invalidates
  the streams of the session, so they map to `SessionDisconnected` (or `MediaServicesReset` for a
  service shutdown): `AudioPlaybackCoordinator` stops and leaves rebuilding to the application, and
  the next `play()` reopens on the current default endpoint.
- `IMMNotificationClient`: a default-endpoint change is reported as
  `AudioRouteChangeReason::DefaultDeviceChanged`, because Windows does not move an open stream to
  the new endpoint. `AudioPlaybackCoordinator` reopens the engine when the reason arrives.
- `IAudioVolumeDuckNotification` (opt-in): `AudioSessionConfiguration::customDucking` registers for
  duck/unduck notifications and reports them as `TransientCanDuck`/ended. Registering disables the
  system attenuation for the session, so the application has to attenuate itself;
  `AudioPlaybackCoordinator` does it with the mixer volume. The default is to let Windows attenuate
  and receive no ducking event.

`AudioSession::currentRoute()` reports the friendly name, the headphone/headset form factor and a
Bluetooth heuristic based on the endpoint's enumerator name, because Windows exposes no Bluetooth
flag. All COM registrations happen on a dedicated MTA thread and `currentRoute()` reads the
snapshot that thread publishes.

The session observes the process's default session on the default endpoint. A stream opened in
exclusive mode, or on a device selected with `AudioStreamBuilder::setDeviceId()` (which the WASAPI
stream ignores), is outside that session; its failures are reported through the stream error
callback and `AudioEngine` instead. A graceful audio-service stop arrives as a
`MediaServicesReset` event; a crash cannot notify the session, so the engine's stream error is the
only signal and the application should recreate the session before retrying.

The Windows-only suite is `tests/tests_AudioSessionWin32.cpp`. Its mapping and lifecycle sections
always run; the sections that change the machine's audio state are opt-in on a real machine (the
default-endpoint sections need at least two active playback endpoints):

```powershell
# mapping, activation, currentRoute, customDucking registration (safe)
<build-dir>\tests\Debug\tests_AudioSessionWin32.exe

# switch the default endpoint and back; also drives the real coordinator
$env:CORAL_TEST_WIN32_ROUTING = '1'; <build-dir>\tests\Debug\tests_AudioSessionWin32.exe

# take the endpoint with an exclusive-mode client (audible interruption for other apps)
$env:CORAL_TEST_WIN32_EXCLUSIVE = '1'; <build-dir>\tests\Debug\tests_AudioSessionWin32.exe
```

The automated suite only checks that the ducking observer registers and unregisters; a real
duck/unduck pair needs a communication application. Verify it manually by enabling
`AudioSessionConfiguration::customDucking`, starting a call in Teams or Discord, and watching the
coordinator move to `Ducking` and back to `Playing`. Bluetooth endpoints expose the media and the
hands-free device separately, so the notification may be tied to the communication endpoint rather
than the media one; a wired endpoint is the more direct check.

### Linux

Desktop Linux has no process-wide audio-focus service, so the ALSA backend provides the route half
of the session contract rather than inventing an interruption:

- The configured usage selects the direction: `AudioUsage::Recording` reports the input route, the
  other usages report the output route. The ALSA `default` PCM is preferred, then `sysdefault`, then
  the first PCM of that direction. `AudioSession::currentRoute()` carries the ALSA hint description
  and headphone/headset and Bluetooth heuristics over the hint text, because ALSA exposes no
  form-factor property.
- While the session is active a watcher thread monitors `/dev/snd` with inotify and re-enumerates
  the PCM hints periodically (which also catches a changed PipeWire/PulseAudio `default` PCM or
  ALSA configuration). A changed endpoint list is reported as `onAudioDeviceListChanged()`; a
  changed selected route is reported as `onRouteChanged()` with `NewDeviceAvailable`,
  `OldDeviceUnavailable` (the selected PCM disappeared) or `DefaultDeviceChanged` (the default PCM
  changed while the old one is still present). The coordinator's `reopenOnDefaultDeviceChange` and
  `pauseOnRouteLoss` settings therefore work on Linux as well.
- No focus request exists, so the platform does not originate interruption events. Applications can
  still use the manual `simulate*` hooks. A machine without any ALSA PCM activates with an empty
  route rather than failing.

The Linux suite is `tests/tests_AudioSessionLinux.cpp`; it needs no sound device and checks the
lifecycle, route selection and repeated activation.

### Engine lifecycle

`AudioEngine` exposes an explicit `State` (`Stopped`, `Prepared`, `Started`, `Paused`,
`Interrupted`, `Failed`), an `AudioEngine::Listener` for state changes/errors, and `recover()`. The
I/O nodes install an `AudioStreamErrorCallback`; a platform stream that closes moves the engine to
`Interrupted` (disconnect) or `Failed` (other error), keeps the graph and player schedules, and
notifies the listener. `recover()` stops, re-prepares and starts the engine, reopening only the
platform streams.

`AudioStreamBuilder` now exposes `setContentType()`, `setInputPreset()` and `setDeviceId()` alongside
the format/rate/channel setters. Android forwards these to AAudio/OpenSL ES; the other backends use
them where the platform has an equivalent and ignore the rest.

### Playback coordinator

`AudioPlaybackCoordinator` binds one `AudioSession` to one engine/player pair and applies the policy
that most applications would otherwise repeat:

- transient interruption: pause, remember the user's playback intent, and resume after the
  interruption only when the platform's `shouldResume` hint allows it;
- transient-can-duck: lower the mixer volume and keep the graph running;
- permanent interruption: pause and never auto-resume;
- output route lost: pause and leave resuming to the application;
- default device changed: reopen the engine on the new default endpoint (Windows and Linux);
- session disconnect/media-services reset: fail, notify the application, and leave rebuilding to
  it.

```cpp
const auto session = coral::AudioSession::Create();
const auto engine = coral::AudioEngine::Create();
const auto player = std::make_shared<coral::AudioPlayerNode>();
const auto mixer = engine->mainMixerNode();

engine->attachNode(player);
engine->connect(player, mixer, format);

auto coordinator = coral::AudioPlaybackCoordinator::Create(session, engine, mixer, player);
coordinator->play();    // activate, start/recover and play
coordinator->pause();   // keep the session active
coordinator->stop();    // stop and, by default, deactivate the session
```

The coordinator owns no graph state beyond the player/mixer volume, so the application keeps its
scheduled buffers and connections. It is covered by `tests_AudioPlaybackCoordinator`.

## Mobile demos

The two demo projects verify the session layer on the platforms where the focus and route rules
actually differ.

### iOS simulator

```sh
./ios/build-simulator.sh                 # build, install and launch
./ios/build-simulator.sh --auto-demo     # run the scripted session sequence
```

The simulator verifies `AVAudioSession` category/activation, the RemoteIO audio unit, the
CoralAudio engine/player, the C++ state machine and the injected events. It cannot produce a real
phone-call interruption, a Bluetooth or wired-headphone route change, or a media-services reset;
those need an iPhone. The app exposes the same `simulate*` hooks for that reason. See
[ios/README.md](ios/README.md).

### Android device

```sh
./android/build.sh --install
./android/build.sh --install --auto-demo
```

The Android demo requests audio focus through a small Java bridge, plays a looping CoralAudio
`AudioPlayerNode`, and pauses/ducks/resumes from the C++ session events. It builds the full `audio`
target; NDK 30 is pinned, and the CoralMedia patch also keeps older NDK libc++ versions working.
Real focus loss can be triggered by another media app or a call; the demo also exposes the
simulator hooks. See [android/README.md](android/README.md).
