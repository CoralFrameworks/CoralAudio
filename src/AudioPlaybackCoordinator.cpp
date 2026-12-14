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

#include <coral/audio/AudioPlaybackCoordinator.h>

#include <minilog/log.h>

#include <algorithm>
#include <string>
#include <utility>

namespace coral {

namespace {

std::shared_ptr<AudioPlaybackCoordinator> lockCoordinator(const std::weak_ptr<AudioPlaybackCoordinator>& weak) {
  return weak.lock();
}

} // namespace anonymous

class AudioPlaybackCoordinator::SessionBridge final : public AudioSessionListener {
  public:
  explicit SessionBridge(std::weak_ptr<AudioPlaybackCoordinator> coordinator)
          : mCoordinator(std::move(coordinator)) {}

  void onInterruptionBegan(const AudioInterruptionType type) override {
    if (const auto coordinator = lockCoordinator(mCoordinator)) {
      coordinator->onInterruptionBegan(type);
    }
  }

  void onInterruptionEnded(const bool shouldResume) override {
    if (const auto coordinator = lockCoordinator(mCoordinator)) {
      coordinator->onInterruptionEnded(shouldResume);
    }
  }

  void onRouteChanged(const AudioRouteChangeReason reason, const AudioRoute& /* previousRoute */,
          const AudioRoute& /* currentRoute */) override {
    if (const auto coordinator = lockCoordinator(mCoordinator)) {
      coordinator->onRouteChanged(reason);
    }
  }

  void onSessionDisconnected() override {
    if (const auto coordinator = lockCoordinator(mCoordinator)) {
      coordinator->onSessionDisconnected();
    }
  }

  void onMediaServicesReset() override {
    if (const auto coordinator = lockCoordinator(mCoordinator)) {
      coordinator->onMediaServicesReset();
    }
  }

  private:
  std::weak_ptr<AudioPlaybackCoordinator> mCoordinator;
};

class AudioPlaybackCoordinator::EngineBridge final : public AudioEngine::Listener {
  public:
  explicit EngineBridge(std::weak_ptr<AudioPlaybackCoordinator> coordinator)
          : mCoordinator(std::move(coordinator)) {}

  void onEngineStateChanged(const AudioEngine::State oldState, const AudioEngine::State newState) override {
    if (const auto coordinator = lockCoordinator(mCoordinator)) {
      coordinator->onEngineStateChanged(oldState, newState);
    }
  }

  void onEngineError(const Error& error) override {
    if (const auto coordinator = lockCoordinator(mCoordinator)) {
      coordinator->onEngineError(error);
    }
  }

  private:
  std::weak_ptr<AudioPlaybackCoordinator> mCoordinator;
};

std::shared_ptr<AudioPlaybackCoordinator> AudioPlaybackCoordinator::Create(const std::shared_ptr<AudioSession>& session,
        const std::shared_ptr<AudioEngine>& engine, const std::shared_ptr<AudioMixerNode>& mixer,
        const std::shared_ptr<AudioPlayerNode>& player) {
  if (!session || !engine || !mixer || !player) {
    MINILOG_ERROR("AudioPlaybackCoordinator needs a session, an engine, a mixer and a player");
    return nullptr;
  }

  auto coordinator =
          std::shared_ptr<AudioPlaybackCoordinator>(new AudioPlaybackCoordinator(session, engine, mixer, player));
  coordinator->mSessionBridge = std::make_shared<SessionBridge>(coordinator);
  coordinator->mEngineBridge = std::make_shared<EngineBridge>(coordinator);
  session->addListener(coordinator->mSessionBridge);
  engine->addListener(coordinator->mEngineBridge);
  return coordinator;
}

AudioPlaybackCoordinator::AudioPlaybackCoordinator(std::shared_ptr<AudioSession> session,
        std::shared_ptr<AudioEngine> engine, std::shared_ptr<AudioMixerNode> mixer,
        std::shared_ptr<AudioPlayerNode> player)
        : mSession(std::move(session)),
          mEngine(std::move(engine)),
          mMixer(std::move(mixer)),
          mPlayer(std::move(player)) {}

AudioPlaybackCoordinator::~AudioPlaybackCoordinator() {
  if (mSession && mSessionBridge) {
    mSession->removeListener(mSessionBridge);
  }
  if (mEngine && mEngineBridge) {
    mEngine->removeListener(mEngineBridge);
  }
}

void AudioPlaybackCoordinator::setConfiguration(const Configuration& configuration) {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  mConfiguration = configuration;
  if (mDucked && mMixer) {
    mMixer->setOutputVolume(mConfiguration.duckVolume);
  }
}

AudioPlaybackCoordinator::Configuration AudioPlaybackCoordinator::configuration() const {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  return mConfiguration;
}

bool AudioPlaybackCoordinator::play(Error** outError) {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  return playLocked(outError);
}

void AudioPlaybackCoordinator::pause() {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  mResumeAfterInterruption = false;
  pauseLocked();
}

void AudioPlaybackCoordinator::stop() {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  mResumeAfterInterruption = false;
  stopLocked();
}

AudioPlaybackCoordinator::State AudioPlaybackCoordinator::state() const {
  return mState.load(std::memory_order_acquire);
}

bool AudioPlaybackCoordinator::isPlaying() const {
  const State current = state();
  return current == State::Playing || current == State::Ducking;
}

void AudioPlaybackCoordinator::addListener(const std::shared_ptr<Listener>& listener) {
  if (!listener) {
    return;
  }
  const std::lock_guard<std::mutex> guard(mListenerLock);
  for (const auto& existing: mListeners) {
    if (existing == listener) {
      return;
    }
  }
  mListeners.push_back(listener);
}

void AudioPlaybackCoordinator::removeListener(const std::shared_ptr<Listener>& listener) {
  const std::lock_guard<std::mutex> guard(mListenerLock);
  mListeners.erase(std::remove(mListeners.begin(), mListeners.end(), listener), mListeners.end());
}

bool AudioPlaybackCoordinator::playLocked(Error** outError) {
  if (state() == State::Playing) {
    return true;
  }
  if (!ensureStartedLocked(outError)) {
    return false;
  }

  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }
  mPlayer->play();
  setState(State::Playing);
  return true;
}

bool AudioPlaybackCoordinator::ensureStartedLocked(Error** outError) {
  Error* activationError = nullptr;
  if (mSession->state() != AudioSessionState::Active && !mSession->activate(&activationError)) {
    const Error error = activationError != nullptr
                                ? *activationError
                                : Error(ErrCode::kNotInit, "the audio session could not be activated");
    delete activationError;
    reportFailure(error, outError);
    return false;
  }
  delete activationError;

  // A default-endpoint change that arrived while the coordinator was paused or interrupted still
  // has to be applied when playback resumes: the open stream is bound to the old endpoint, and
  // only recover() reopens it on the new default.
  const bool reopen = mReopenPending;
  mReopenPending = false;

  if (reopen || mEngine->state() == AudioEngine::State::Interrupted || mEngine->state() == AudioEngine::State::Failed) {
    if (const auto recoverError = mEngine->recover(); recoverError.has_value()) {
      reportFailure(*recoverError, outError);
      return false;
    }
  } else if (!mEngine->isRunning()) {
    if (const auto startError = mEngine->start(); startError.has_value()) {
      reportFailure(*startError, outError);
      return false;
    }
  }
  return true;
}

void AudioPlaybackCoordinator::pauseLocked() {
  const State current = state();
  if (current == State::Stopped || current == State::Paused || current == State::Failed ||
          current == State::Interrupted) {
    return;
  }

  mPlayer->pause();
  if (mEngine && mEngine->isRunning()) {
    mEngine->pause();
  }
  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }
  setState(State::Paused);
}

void AudioPlaybackCoordinator::stopLocked() {
  mReopenPending = false;
  mPlayer->stop();
  if (mEngine) {
    mEngine->stop();
  }
  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }
  if (mConfiguration.deactivateSessionOnStop && mSession) {
    mSession->deactivate();
  }
  setState(State::Stopped);
}

void AudioPlaybackCoordinator::reportFailure(const Error& error, Error** outError) {
  setState(State::Failed);
  notifyError(error);
  if (outError != nullptr) {
    *outError = new Error(error);
  }
}

void AudioPlaybackCoordinator::restoreVolume() {
  if (mMixer) {
    mMixer->setOutputVolume(mSavedVolume);
  }
}

void AudioPlaybackCoordinator::reopenLocked() {
  // The platform changed the default endpoint without moving the open stream. Reopening is what
  // puts the audio on the endpoint the user selected: recover() stops, re-prepares and starts the
  // engine, and the stream builder asks for the default endpoint again.
  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }
  mPlayer->pause();
  if (const auto error = mEngine->recover(); error.has_value()) {
    reportFailure(*error, nullptr);
    return;
  }
  mPlayer->play();
  setState(State::Playing);
}

void AudioPlaybackCoordinator::onInterruptionBegan(const AudioInterruptionType type) {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  const State current = state();
  const bool wasPlaying = current == State::Playing || current == State::Ducking;
  mResumeAfterInterruption = wasPlaying && mConfiguration.resumeAfterTransientInterruption;

  if (!wasPlaying) {
    return;
  }

  if (type == AudioInterruptionType::Permanent) {
    mResumeAfterInterruption = false;
  }

  if (type == AudioInterruptionType::TransientCanDuck && mConfiguration.duckWhenPossible && mMixer) {
    if (!mDucked) {
      mSavedVolume = mMixer->getOutputVolume();
    }
    mMixer->setOutputVolume(mConfiguration.duckVolume);
    mDucked = true;
    setState(State::Ducking);
    return;
  }

  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }
  mPlayer->pause();
  if (mEngine && mEngine->isRunning()) {
    mEngine->pause();
  }
  setState(State::Interrupted);
}

void AudioPlaybackCoordinator::onInterruptionEnded(const bool shouldResume) {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);

  if (mDucked && state() == State::Ducking) {
    if (!playLocked(nullptr)) {
      setState(State::Failed);
    }
    return;
  }
  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }

  const bool wasInterrupted = state() == State::Interrupted;
  const bool resume = wasInterrupted && mResumeAfterInterruption && shouldResume;
  mResumeAfterInterruption = false;

  if (resume) {
    if (!playLocked(nullptr)) {
      setState(State::Failed);
    }
  } else if (wasInterrupted) {
    setState(State::Paused);
  }
}

void AudioPlaybackCoordinator::onRouteChanged(const AudioRouteChangeReason reason) {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  if (reason == AudioRouteChangeReason::DefaultDeviceChanged) {
    // Windows changes the default endpoint without moving an open stream. Reopening is what
    // puts the audio on the device the user selected; when playback is paused or interrupted,
    // remember it and reopen on the next play().
    if (!mConfiguration.reopenOnDefaultDeviceChange) {
      return;
    }
    if (isPlaying()) {
      reopenLocked();
    } else {
      mReopenPending = true;
    }
    return;
  }
  if (reason != AudioRouteChangeReason::OldDeviceUnavailable || !mConfiguration.pauseOnRouteLoss) {
    return;
  }
  if (!isPlaying()) {
    return;
  }

  mResumeAfterInterruption = false;
  mPlayer->pause();
  if (mEngine && mEngine->isRunning()) {
    mEngine->pause();
  }
  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }
  setState(State::Paused);
}

void AudioPlaybackCoordinator::onSessionDisconnected() {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  mResumeAfterInterruption = false;
  mReopenPending = false;
  mPlayer->pause();
  if (mEngine) {
    mEngine->stop();
  }
  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }
  setState(State::Failed);
  notifyError(Error(ErrCode::kNotInit, "the audio session was disconnected"));
}

void AudioPlaybackCoordinator::onMediaServicesReset() {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  mResumeAfterInterruption = false;
  mReopenPending = false;
  mPlayer->stop();
  if (mEngine) {
    mEngine->stop();
  }
  if (mDucked) {
    restoreVolume();
    mDucked = false;
  }
  setState(State::Failed);
  notifyError(Error(ErrCode::kNotInit, "the platform media services were reset"));
}

void AudioPlaybackCoordinator::onEngineStateChanged(const AudioEngine::State /* oldState */,
        const AudioEngine::State newState) {
  if (newState != AudioEngine::State::Interrupted && newState != AudioEngine::State::Failed) {
    return;
  }

  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  if (state() == State::Playing || state() == State::Ducking || state() == State::Interrupted) {
    if (mDucked) {
      restoreVolume();
      mDucked = false;
    }
    setState(newState == AudioEngine::State::Failed ? State::Failed : State::Interrupted);
  }
}

void AudioPlaybackCoordinator::onEngineError(const Error& error) {
  const std::lock_guard<std::recursive_mutex> guard(mControlLock);
  if (state() == State::Playing || state() == State::Ducking || state() == State::Interrupted) {
    if (mDucked) {
      restoreVolume();
      mDucked = false;
    }
    setState(State::Failed);
  }
  notifyError(error);
}

void AudioPlaybackCoordinator::setState(const State state) {
  const State oldState = mState.exchange(state, std::memory_order_acq_rel);
  if (oldState == state) {
    return;
  }

  std::vector<std::shared_ptr<Listener>> listeners;
  {
    const std::lock_guard<std::mutex> guard(mListenerLock);
    listeners = mListeners;
  }
  for (const auto& listener: listeners) {
    if (listener) {
      listener->onCoordinatorStateChanged(oldState, state);
    }
  }
}

void AudioPlaybackCoordinator::notifyError(const Error& error) {
  std::vector<std::shared_ptr<Listener>> listeners;
  {
    const std::lock_guard<std::mutex> guard(mListenerLock);
    listeners = mListeners;
  }
  for (const auto& listener: listeners) {
    if (listener) {
      listener->onCoordinatorError(error);
    }
  }
}

} // namespace coral
