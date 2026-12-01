# CoralAudio Android AudioSession demo

A plain Android Activity that exercises the cross-platform `coral::AudioSession` and the CoralAudio
audio engine on a device. The native side builds an `AudioEngine` with a looping `AudioPlayerNode`,
and the playback coordinator pauses, ducks or resumes it according to the focus/route events.

The demo links the full `audio` target. It pins `ndkVersion = "30.0.16248370"` for reproducibility.
The sibling CoralMedia checkout already uses a portable classic-locale parser instead of
floating-point `std::from_chars`, so older NDK libc++ versions also build the engine. Changes to
CoralCore or CoralMedia are made in those sibling repositories and committed there directly.

## Build and install

```sh
./android/build.sh --install
```

The script uses `gradle` when it is on `PATH`, otherwise the checked-in Gradle wrapper. It sets
`ANDROID_HOME` to `~/Library/Android/sdk` and `JAVA_HOME` to Android Studio's JBR when they are not
already set.

Requirements: JDK 17+, Android SDK platform 37, NDK 30.0.16248370 and CMake 4.1.2 (the versions in
this checkout's Android Studio).

To run the scripted sequence:

```sh
./android/build.sh --install --auto-demo
```

Or launch it manually:

```sh
adb shell am start -n com.coral.audio.demo/.MainActivity --ez auto_demo true
```

## What to look for

- `Session activated.` proves that `AudioManager.requestAudioFocus` was granted.
- `CoralAudio tone buffer scheduled` and `Playback started.` prove the engine is rendering.
- **Simulate interruption** / **End interruption** exercise the C++ state machine and the native
  pause/resume policy; the playback coordinator applies it.
- **Simulate duck** lowers the mixer output to 0.2 and **End interruption** restores it.
- **Simulate route loss** and **Simulate service reset** exercise the pause and rebuild paths.
- A real interruption can be triggered by starting another media app, receiving a call, or asking
  the system for focus. The focus stack is visible in `adb shell dumpsys audio`; a granted request
  from this app looks like:

  ```
  Audio Focus stack entries (last is top of stack):
    source:... -- pack: com.coral.audio.demo -- gain: GAIN -- loss: none -- notified: true ...
  ```

The Java bridge is `app/src/main/java/com/coral/audio/demo/AudioSessionBridge.java`. Its class name
and the two `nativeOnFocusChange` / `nativeOnRouteChange` symbols are the contract with
`src/platform/android/AudioSessionAndroid.cpp`.

## Files

| File | Purpose |
| --- | --- |
| `app/src/main/java/.../MainActivity.java` | UI and the scripted demo |
| `app/src/main/java/.../AudioSessionBridge.java` | AudioManager focus and device callbacks |
| `app/src/main/cpp/native-lib.cpp` | JNI entry points, CoralAudio engine and playback coordinator |
| `app/src/main/cpp/CMakeLists.txt` | Builds `native-lib` and the `audio` target |
| `build.sh` | Build, install and launch helper |
