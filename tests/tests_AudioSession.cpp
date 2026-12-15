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

#include <coral/audio/AudioSession.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <optional>

namespace {

class Recorder final : public coral::AudioSessionListener {
  public:
  void onInterruptionBegan(const coral::AudioInterruptionType type) override {
    {
      const std::lock_guard<std::mutex> guard(mLock);
      mLastInterruption = type;
    }
    mCondition.notify_all();
  }

  void onInterruptionEnded(const bool shouldResume) override {
    {
      const std::lock_guard<std::mutex> guard(mLock);
      mShouldResume = shouldResume;
      mEnded = true;
    }
    mCondition.notify_all();
  }

  void onRouteChanged(const coral::AudioRouteChangeReason reason, const coral::AudioRoute& /* previousRoute */,
          const coral::AudioRoute& /* currentRoute */) override {
    {
      const std::lock_guard<std::mutex> guard(mLock);
      mLastRouteChange = reason;
    }
    mCondition.notify_all();
  }

  void onAudioDeviceListChanged() override {
    {
      const std::lock_guard<std::mutex> guard(mLock);
      mDeviceListChanges++;
    }
    mCondition.notify_all();
  }

  void onMediaServicesReset() override {
    {
      const std::lock_guard<std::mutex> guard(mLock);
      mReset = true;
    }
    mCondition.notify_all();
  }

  void onSessionStateChanged(const coral::AudioSessionState oldState,
          const coral::AudioSessionState newState) override {
    {
      const std::lock_guard<std::mutex> guard(mLock);
      mOldState = oldState;
      mNewState = newState;
      mStateChanges++;
    }
    mCondition.notify_all();
  }

  bool waitInterruptionBegan() {
    std::unique_lock<std::mutex> lock(mLock);
    return mCondition.wait_for(lock, std::chrono::seconds(2), [this] { return mStateChanges > 0; });
  }

  bool waitEnded() {
    std::unique_lock<std::mutex> lock(mLock);
    return mCondition.wait_for(lock, std::chrono::seconds(2), [this] { return mEnded; });
  }

  bool waitRouteChange() {
    std::unique_lock<std::mutex> lock(mLock);
    return mCondition.wait_for(lock, std::chrono::seconds(2), [this] { return mLastRouteChange.has_value(); });
  }

  bool waitDeviceListChange(const int count = 1) {
    std::unique_lock<std::mutex> lock(mLock);
    return mCondition.wait_for(lock, std::chrono::seconds(2),
      [this, count] { return mDeviceListChanges >= count; });
  }

  bool waitReset() {
    std::unique_lock<std::mutex> lock(mLock);
    return mCondition.wait_for(lock, std::chrono::seconds(2), [this] { return mReset; });
  }

  bool waitStateChanges(const int count) {
    std::unique_lock<std::mutex> lock(mLock);
    return mCondition.wait_for(lock, std::chrono::seconds(2), [this, count] { return mStateChanges >= count; });
  }

  [[nodiscard]] coral::AudioRouteChangeReason lastRouteChange() const {
    const std::lock_guard<std::mutex> guard(mLock);
    return mLastRouteChange.value_or(coral::AudioRouteChangeReason::Unknown);
  }

  [[nodiscard]] int stateChanges() const {
    const std::lock_guard<std::mutex> guard(mLock);
    return mStateChanges;
  }

  [[nodiscard]] coral::AudioSessionState oldState() const {
    const std::lock_guard<std::mutex> guard(mLock);
    return mOldState;
  }

  [[nodiscard]] coral::AudioSessionState newState() const {
    const std::lock_guard<std::mutex> guard(mLock);
    return mNewState;
  }

  [[nodiscard]] unsigned char lastInterruption() const {
    const std::lock_guard<std::mutex> guard(mLock);
    return static_cast<unsigned char>(mLastInterruption);
  }

  [[nodiscard]] bool shouldResume() const {
    const std::lock_guard<std::mutex> guard(mLock);
    return mShouldResume;
  }

  private:
  mutable std::mutex mLock;
  std::condition_variable mCondition;
  coral::AudioInterruptionType mLastInterruption = coral::AudioInterruptionType::Transient;
  std::optional<coral::AudioRouteChangeReason> mLastRouteChange;
  coral::AudioSessionState mOldState = coral::AudioSessionState::Inactive;
  coral::AudioSessionState mNewState = coral::AudioSessionState::Inactive;
  bool mEnded = false;
  bool mReset = false;
  bool mShouldResume = false;
  int mDeviceListChanges = 0;
  int mStateChanges = 0;
};

int failures = 0;

void check(const bool condition, const char* message) {
  std::printf("  %s %s\n", condition ? "ok  " : "FAIL", message);
  if (!condition) {
    failures++;
  }
}

} // namespace anonymous

int main() {
  using namespace coral;

  std::printf("AudioSession state machine\n");

  auto session = AudioSession::Create();
  auto listener = std::make_shared<Recorder>();
  session->addListener(listener);

  check(session->state() == AudioSessionState::Inactive, "a new session is inactive");

  Error* error = nullptr;
  check(session->configure(AudioSessionConfiguration{}, &error), "configure succeeds");
  delete error;
  error = nullptr;

  check(session->activate(&error), "activate succeeds");
  delete error;
  check(listener->waitStateChanges(1), "activation reports a state change");
  check(session->state() == AudioSessionState::Active, "the session is active");
  check(listener->oldState() == AudioSessionState::Inactive && listener->newState() == AudioSessionState::Active,
          "the activation transition is inactive -> active");

  session->simulateInterruption(AudioInterruptionType::TransientCanDuck, true);
  check(listener->waitStateChanges(2), "interruption reports a state change");
  check(session->state() == AudioSessionState::Interrupted, "the session is interrupted");
  check(listener->lastInterruption() == static_cast<unsigned char>(AudioInterruptionType::TransientCanDuck),
          "the interruption type reaches the listener");

  session->simulateInterruptionEnded(true);
  check(listener->waitEnded(), "the interruption end reaches the listener");
  check(listener->shouldResume(), "the resume hint reaches the listener");
  check(session->state() == AudioSessionState::Interrupted,
          "the session stays interrupted until the application re-activates it");

  check(session->activate(&error), "re-activation succeeds");
  delete error;
  check(session->state() == AudioSessionState::Active, "the session is active again");

  AudioRoute previous;
  previous.name = "headphones";
  AudioRoute current;
  current.name = "speaker";
  session->simulateRouteChange(AudioRouteChangeReason::OldDeviceUnavailable, previous, current);
  check(listener->waitRouteChange(), "a route change reaches the listener");
  check(listener->lastRouteChange() == AudioRouteChangeReason::OldDeviceUnavailable,
          "the route change reason reaches the listener");

  session->simulateAudioDeviceListChanged();
  check(listener->waitDeviceListChange(), "a device-list change reaches the listener");

  session->simulateMediaServicesReset();
  check(listener->waitReset(), "a service reset reaches the listener");
  check(session->state() == AudioSessionState::Inactive, "a reset deactivates the session");

  session->removeListener(listener);
  session->deactivate();

  if (failures == 0) {
    std::printf("All AudioSession checks passed\n");
  } else {
    std::printf("%d AudioSession check(s) failed\n", failures);
  }
  return failures == 0 ? 0 : 1;
}
