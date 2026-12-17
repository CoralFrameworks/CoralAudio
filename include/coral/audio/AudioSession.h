/*
 * Copyright (C) 2026 The Coral Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef CORAL_AUDIO_AUDIO_SESSION_H
#define CORAL_AUDIO_AUDIO_SESSION_H

#include <coral/audio/AudioTypes.h>

#include <memory>
#include <string>

namespace coral {

/**
 * The intent of the audio an application is about to play or record.
 *
 * The session maps this to the platform's own categories and usage values. It is deliberately
 * coarser than AVAudioSessionCategory or Android AudioAttributes: the platform backends keep the
 * details that only their own APIs understand.
 */
enum class AudioUsage : uint8_t {
  Media = 0,
  Movie = 1,
  VoiceCommunication = 2,
  Recording = 3,
  Ambient = 4,
};

/**
 * Why the system stopped or reduced this application's audio.
 */
enum class AudioInterruptionType : uint8_t {
  /** The application may resume when the interruption ends. */
  Transient = 0,
  /** The application may keep playing at a reduced volume instead of pausing. */
  TransientCanDuck = 1,
  /** The application must stop and must not resume automatically. */
  Permanent = 2,
};

/**
 * The platform-independent reasons a route change is reported to the application.
 */
enum class AudioRouteChangeReason : uint8_t {
  Unknown = 0,
  OldDeviceUnavailable = 1,
  NewDeviceAvailable = 2,
  CategoryChange = 3,
  Override = 4,
  /**
   * The system default output endpoint changed and the platform did not move the existing
   * streams to it. Windows reports this: the application has to reopen its stream on the new
   * default endpoint. Linux reports it when the ALSA default PCM changes while the previous one is
   * still present; an ALSA stream is not moved to the new default either. iOS and Android route the
   * existing streams themselves and never report it.
   */
  DefaultDeviceChanged = 5,
};

/**
 * The current output route, as far as the platform exposes it.
 */
struct AudioRoute {
  std::string name;
  bool isHeadphones = false;
  bool isBluetooth = false;

  bool operator==(const AudioRoute& other) const {
    return name == other.name && isHeadphones == other.isHeadphones && isBluetooth == other.isBluetooth;
  }
  bool operator!=(const AudioRoute& other) const { return !(*this == other); }
};

/**
 * The application's audio intent for the session.
 */
struct AudioSessionConfiguration {
  AudioUsage usage = AudioUsage::Media;
  /**
   * Mix with other applications instead of interrupting them. On iOS this is the
   * AVAudioSessionCategoryOptionMixWithOthers option; Android does not have an equivalent and
   * ignores it. Desktop Linux has no focus model and ignores it as well.
   */
  bool mixWithOthers = false;
  /**
   * Ask the platform to duck other applications while this one plays, when the platform supports
   * it. On iOS this is AVAudioSessionCategoryOptionDuckOthers; Android ignores it.
   */
  bool duckOthers = false;
  /**
   * Handle the platform's communication ducking instead of letting the system attenuate.
   *
   * Windows only. When true, the session registers for the ducking notifications and the system
   * stops applying its default attenuation, so the application has to react to
   * `AudioInterruptionType::TransientCanDuck` itself; `AudioPlaybackCoordinator` lowers the mixer
   * volume. When false, Windows attenuates the stream itself and no ducking event is reported.
   * iOS and Android always report ducking and ignore this setting.
   */
  bool customDucking = false;
};

/**
 * The lifecycle state of the session.
 *
 * `Interrupted` means the system has taken the audio away and the application has not activated
 * the session again. An interruption ending does not move the state back to `Active`: activation
 * is an explicit step, which is what lets the application decide whether to resume.
 */
enum class AudioSessionState : uint8_t {
  Inactive = 0,
  Active = 1,
  Interrupted = 2,
};

/**
 * Receives the platform events of an AudioSession.
 *
 * Callbacks are delivered on the session's control thread, never on the audio render thread. The
 * application is expected to post the playback decision to its own control queue and to call
 * `AudioSession::activate()` before it resumes audio.
 */
class AudioSessionListener {
  public:
  virtual ~AudioSessionListener() = default;

  /** The system interrupted audio. `Permanent` must not be resumed automatically. */
  virtual void onInterruptionBegan(AudioInterruptionType /* type */) {}

  /**
   * The interruption ended. `shouldResume` is the platform's hint, not a command: the application
   * still has to decide, activate the session and restart playback.
   */
  virtual void onInterruptionEnded(bool /* shouldResume */) {}

  /** The output route changed, for example because headphones were unplugged. */
  virtual void onRouteChanged(AudioRouteChangeReason /* reason */, const AudioRoute& /* previousRoute */,
          const AudioRoute& /* currentRoute */) {}

  /**
   * The platform's audio endpoint list changed.
   *
   * @discussion Windows reports this when an endpoint is added, removed, changes state or changes
   * its properties, and when the default endpoint changes. Applications should re-run
   * `enumerateAudioOutputDevices()` and `enumerateAudioInputDevices()` on the control thread; the
   * callback itself never runs on the audio render thread. Platforms without endpoint notifications
   * do not call it.
   */
  virtual void onAudioDeviceListChanged() {}

  /** The platform audio service disconnected this session; the stream must be rebuilt. */
  virtual void onSessionDisconnected() {}

  /** The platform audio service was reset; every audio object has to be rebuilt. */
  virtual void onMediaServicesReset() {}

  /** The session state changed. Useful for a status display. */
  virtual void onSessionStateChanged(AudioSessionState /* oldState */, AudioSessionState /* newState */) {}
};

/**
 * A process-wide audio policy and platform event source.
 *
 * This is the cross-platform counterpart of the parts of AVAudioSession and Android's
 * AudioFocusRequest that concern playback policy, and of the WASAPI session/endpoint
 * notifications on Windows. It does not render audio and it does not start
 * or stop an AudioEngine: the application, or a playback coordinator on top of it, decides what to
 * do when an interruption or a route change is reported.
 *
 * One AudioSession should exist per process. It holds the platform category/focus and forwards the
 * platform notifications to every registered listener.
 */
class AudioSession {
  public:
  /**
   * Creates a session. It is inactive until `activate()` succeeds.
   */
  static std::shared_ptr<AudioSession> Create();

  ~AudioSession();
  AudioSession(const AudioSession&) = delete;
  AudioSession& operator=(const AudioSession&) = delete;

  /**
   * Applies the category/usage and options to the platform.
   *
   * On Windows the usage selects the endpoint direction (render or capture) at activation; a
   * change made while the session is active takes effect on the next activation.
   *
   * @param configuration the desired session policy
   * @param outError optional error description
   * @return true on success
   */
  bool configure(const AudioSessionConfiguration& configuration, Error** outError = nullptr);

  /**
   * Activates the session and, on platforms that have one, requests audio focus.
   *
   * Windows has no focus request: activation registers the default-endpoint observers instead and
   * fails when the Windows audio service has no default endpoint for the configured usage.
   *
   * @return true when the platform granted the session
   */
  bool activate(Error** outError = nullptr);

  /**
   * Releases audio focus and deactivates the platform session. Playback should already be paused.
   */
  void deactivate();

  [[nodiscard]] AudioSessionState state() const;
  [[nodiscard]] AudioRoute currentRoute() const;
  [[nodiscard]] AudioSessionConfiguration configuration() const;

  void addListener(const std::shared_ptr<AudioSessionListener>& listener);
  void removeListener(const std::shared_ptr<AudioSessionListener>& listener);

  // ================================================================================================
  // Test and simulator hooks
  // ================================================================================================
  // The iOS simulator cannot produce a real phone-call interruption or a Bluetooth route change.
  // These methods push the same events through the same dispatch path as the platform backends, so
  // the recovery logic and the demo UI can be exercised without a device.
  void simulateInterruption(AudioInterruptionType type, bool shouldResume = true);
  void simulateInterruptionEnded(bool shouldResume = true);
  void simulateRouteChange(AudioRouteChangeReason reason, const AudioRoute& previousRoute = {},
          const AudioRoute& currentRoute = {});
  void simulateAudioDeviceListChanged();
  void simulateSessionDisconnected();
  void simulateMediaServicesReset();

  private:
  AudioSession();

  class Impl;
  std::shared_ptr<Impl> mImpl;
};

} // namespace coral

#endif // CORAL_AUDIO_AUDIO_SESSION_H
