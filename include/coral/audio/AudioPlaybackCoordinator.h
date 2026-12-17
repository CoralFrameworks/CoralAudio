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

#ifndef CORAL_AUDIO_AUDIO_PLAYBACK_COORDINATOR_H
#define CORAL_AUDIO_AUDIO_PLAYBACK_COORDINATOR_H

#include <coral/audio/AudioEngine.h>
#include <coral/audio/AudioMixerNode.h>
#include <coral/audio/AudioPlayerNode.h>
#include <coral/audio/AudioSession.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace coral {

/**
 * Binds an AudioSession to an AudioEngine/player pair and applies a safe playback policy to the
 * session's interruptions and route changes.
 *
 * The coordinator is intentionally a policy layer: the application still owns the graph and the
 * scheduled audio. It calls `play()`, `pause()` and `stop()` on the coordinator instead of on the
 * engine/player directly, and it observes `Listener` for the resulting state.
 *
 * Default policy:
 *
 * - transient interruption: pause and resume after the interruption if the system allows it;
 * - transient-can-duck: lower the mixer volume and keep playing;
 * - permanent interruption: stop playback and do not resume;
 * - old route unavailable: pause and require the application to resume;
 * - default device changed: reopen the engine on the new default endpoint (Windows);
 * - session disconnect / media services reset: fail and leave rebuilding to the application.
 */
class AudioPlaybackCoordinator final : public std::enable_shared_from_this<AudioPlaybackCoordinator> {
  public:
  enum class State : uint8_t {
    Stopped = 0,
    Playing = 1,
    Paused = 2,
    Ducking = 3,
    Interrupted = 4,
    Failed = 5,
  };

  struct Configuration {
    /** Resume after a transient interruption when the platform's shouldResume hint is true. */
    bool resumeAfterTransientInterruption = true;
    /** Keep playing at `duckVolume` for a TransientCanDuck interruption. */
    bool duckWhenPossible = true;
    /** The mixer output volume while ducked. */
    float duckVolume = 0.2F;
    /** Pause when the active output route disappears. */
    bool pauseOnRouteLoss = true;
    /**
     * Reopen the engine on the new default endpoint when the session reports
     * `AudioRouteChangeReason::DefaultDeviceChanged`.
     *
     * Only platforms that do not migrate existing streams by themselves report that reason
     * (Windows and Linux); the setting is inert on iOS and Android.
     */
    bool reopenOnDefaultDeviceChange = true;
    /** Deactivate the AudioSession when the application calls stop(). */
    bool deactivateSessionOnStop = true;
  };

  /**
   * Receives coordinator events. Callbacks run on the thread that reported the session/engine
   * event; they should not block.
   */
  class Listener {
public:
    virtual ~Listener() = default;

    virtual void onCoordinatorStateChanged(State /* oldState */, State /* newState */) {}

    virtual void onCoordinatorError(const Error& /* error */) {}
  };

  static std::shared_ptr<AudioPlaybackCoordinator> Create(const std::shared_ptr<AudioSession>& session,
          const std::shared_ptr<AudioEngine>& engine, const std::shared_ptr<AudioMixerNode>& mixer,
          const std::shared_ptr<AudioPlayerNode>& player);

  ~AudioPlaybackCoordinator();

  AudioPlaybackCoordinator(const AudioPlaybackCoordinator&) = delete;
  AudioPlaybackCoordinator& operator=(const AudioPlaybackCoordinator&) = delete;

  void setConfiguration(const Configuration& configuration);
  [[nodiscard]] Configuration configuration() const;

  /** Activates the session, starts/recover the engine and plays the player. */
  bool play(Error** outError = nullptr);

  /** Pauses playback and keeps the session active for a later play(). */
  void pause();

  /** Stops playback and, by default, deactivates the session. */
  void stop();

  [[nodiscard]] State state() const;
  [[nodiscard]] bool isPlaying() const;

  void addListener(const std::shared_ptr<Listener>& listener);
  void removeListener(const std::shared_ptr<Listener>& listener);

  private:
  class SessionBridge;
  class EngineBridge;

  AudioPlaybackCoordinator(std::shared_ptr<AudioSession> session, std::shared_ptr<AudioEngine> engine,
          std::shared_ptr<AudioMixerNode> mixer, std::shared_ptr<AudioPlayerNode> player);

  void onInterruptionBegan(AudioInterruptionType type);
  void onInterruptionEnded(bool shouldResume);
  void onRouteChanged(AudioRouteChangeReason reason);
  void onSessionDisconnected();
  void onMediaServicesReset();
  void onEngineStateChanged(AudioEngine::State oldState, AudioEngine::State newState);
  void onEngineError(const Error& error);

  bool playLocked(Error** outError);
  bool ensureStartedLocked(Error** outError);
  void pauseLocked();
  void stopLocked();
  void reopenLocked();

  void reportFailure(const Error& error, Error** outError);
  void setState(State state);
  void notifyError(const Error& error);
  void restoreVolume();

  mutable std::recursive_mutex mControlLock;
  std::mutex mListenerLock;
  std::vector<std::shared_ptr<Listener>> mListeners;

  std::shared_ptr<AudioSession> mSession;
  std::shared_ptr<AudioEngine> mEngine;
  std::shared_ptr<AudioMixerNode> mMixer;
  std::shared_ptr<AudioPlayerNode> mPlayer;

  std::shared_ptr<SessionBridge> mSessionBridge;
  std::shared_ptr<EngineBridge> mEngineBridge;

  Configuration mConfiguration;
  std::atomic<State> mState{ State::Stopped };
  bool mResumeAfterInterruption = false;
  /** A default-device change arrived while the coordinator was not playing. */
  bool mReopenPending = false;
  bool mDucked = false;
  float mSavedVolume = 1.0F;
};

} // namespace coral

#endif // CORAL_AUDIO_AUDIO_PLAYBACK_COORDINATOR_H
