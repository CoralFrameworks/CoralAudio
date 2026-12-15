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

#include "private/audio/AudioSessionBackend.h"

#include <minilog/log.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace coral {

namespace {

Error* makeError(std::string message) { return new Error(ErrCode::kNotInit, std::move(message)); }

/**
 * A single worker thread that serializes listener calls. Platform notifications arrive on
 * different threads (the main thread, a binder thread, a COM thread), and the graph must never be
 * touched from the audio render thread, so every event is posted here first.
 */
class EventDispatcher {
  public:
  EventDispatcher()
          : mThread([this] { run(); }) {}

  ~EventDispatcher() { stop(); }

  void post(std::function<void()> task) {
    {
      const std::lock_guard<std::mutex> guard(mLock);
      if (mStopping) {
        return;
      }
      mTasks.push_back(std::move(task));
    }
    mCondition.notify_one();
  }

  private:
  void run() {
    for (;;) {
      std::function<void()> task;
      {
        std::unique_lock<std::mutex> lock(mLock);
        mCondition.wait(lock, [this] { return mStopping || !mTasks.empty(); });
        if (mStopping && mTasks.empty()) {
          return;
        }
        task = std::move(mTasks.front());
        mTasks.pop_front();
      }
      try {
        task();
      } catch (const std::exception& exception) {
        MINILOG_ERROR("AudioSession listener threw: {}", exception.what());
      } catch (...) {
        MINILOG_ERROR("AudioSession listener threw an unknown exception");
      }
    }
  }

  void stop() {
    {
      const std::lock_guard<std::mutex> guard(mLock);
      if (mStopping) {
        return;
      }
      mStopping = true;
    }
    mCondition.notify_all();
    if (mThread.joinable()) {
      mThread.join();
    }
  }

  std::mutex mLock;
  std::condition_variable mCondition;
  std::deque<std::function<void()>> mTasks;
  bool mStopping = false;
  std::thread mThread;
};

} // namespace anonymous

class AudioSession::Impl : public std::enable_shared_from_this<AudioSession::Impl> {
  public:
  Impl()
          : mBackend(CreateAudioSessionBackend()) {}

  ~Impl() = default;

  void initialize() {
    if (!mBackend) {
      MINILOG_ERROR("No AudioSession backend is available for this platform");
      return;
    }
    const std::weak_ptr<Impl> weak = weak_from_this();
    mBackend->setEventCallback([weak](AudioSessionBackendEvent event) {
      if (const auto self = weak.lock()) {
        self->enqueueEvent(std::move(event));
      }
    });
    mRoute = mBackend->currentRoute();
  }

  bool configure(const AudioSessionConfiguration& configuration, Error** outError) {
    if (!mBackend) {
      setError(outError, "the audio session backend is unavailable");
      return false;
    }
    std::string error;
    if (!mBackend->configure(configuration, &error)) {
      setError(outError, error);
      return false;
    }
    {
      const std::lock_guard<std::mutex> guard(mLock);
      mConfiguration = configuration;
    }
    mRoute = mBackend->currentRoute();
    return true;
  }

  bool activate(Error** outError) {
    if (mState.load(std::memory_order_acquire) == AudioSessionState::Active) {
      return true;
    }
    if (!mBackend) {
      setError(outError, "the audio session backend is unavailable");
      return false;
    }
    std::string error;
    if (!mBackend->activate(&error)) {
      setError(outError, error);
      return false;
    }
    mRoute = mBackend->currentRoute();
    changeState(AudioSessionState::Active);
    return true;
  }

  void deactivate() {
    if (mBackend) {
      mBackend->deactivate();
    }
    changeState(AudioSessionState::Inactive);
  }

  [[nodiscard]] AudioSessionState state() const { return mState.load(std::memory_order_acquire); }

  [[nodiscard]] AudioRoute currentRoute() const {
    const std::lock_guard<std::mutex> guard(mLock);
    if (mBackend) {
      return mBackend->currentRoute();
    }
    return mRoute;
  }

  [[nodiscard]] AudioSessionConfiguration configuration() const {
    const std::lock_guard<std::mutex> guard(mLock);
    return mConfiguration;
  }

  void addListener(const std::shared_ptr<AudioSessionListener>& listener) {
    if (!listener) {
      return;
    }
    const std::lock_guard<std::mutex> guard(mLock);
    for (const auto& existing: mListeners) {
      if (existing == listener) {
        return;
      }
    }
    mListeners.push_back(listener);
  }

  void removeListener(const std::shared_ptr<AudioSessionListener>& listener) {
    const std::lock_guard<std::mutex> guard(mLock);
    mListeners.erase(std::remove(mListeners.begin(), mListeners.end(), listener), mListeners.end());
  }

  void simulateInterruption(const AudioInterruptionType type, const bool shouldResume) {
    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::InterruptionBegan;
    event.interruptionType = type;
    event.shouldResume = shouldResume;
    enqueueEvent(std::move(event));
  }

  void simulateInterruptionEnded(const bool shouldResume) {
    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::InterruptionEnded;
    event.shouldResume = shouldResume;
    enqueueEvent(std::move(event));
  }

  void simulateRouteChange(const AudioRouteChangeReason reason, const AudioRoute& previousRoute,
          const AudioRoute& currentRoute) {
    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::RouteChanged;
    event.routeChangeReason = reason;
    event.previousRoute = previousRoute;
    event.currentRoute = currentRoute;
    enqueueEvent(std::move(event));
  }

  void simulateAudioDeviceListChanged() {
    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::AudioDeviceListChanged;
    enqueueEvent(std::move(event));
  }

  void simulateSessionDisconnected() {
    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::SessionDisconnected;
    enqueueEvent(std::move(event));
    changeState(AudioSessionState::Inactive);
  }

  void simulateMediaServicesReset() {
    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::MediaServicesReset;
    enqueueEvent(std::move(event));
    changeState(AudioSessionState::Inactive);
  }

  private:
  static void setError(Error** outError, std::string message) {
    MINILOG_ERROR("AudioSession: {}", message);
    if (outError != nullptr) {
      *outError = makeError(std::move(message));
    }
  }

  void enqueueEvent(AudioSessionBackendEvent event) {
    const std::weak_ptr<Impl> weak = weak_from_this();
    mDispatcher.post([weak, event = std::move(event)]() mutable {
      if (const auto self = weak.lock()) {
        self->handleEvent(event);
      }
    });
  }

  void handleEvent(const AudioSessionBackendEvent& event) {
    switch (event.type) {
      case AudioSessionBackendEventType::InterruptionBegan:
        changeState(AudioSessionState::Interrupted);
        notify([type = event.interruptionType](AudioSessionListener& listener) { listener.onInterruptionBegan(type); });
        break;

      case AudioSessionBackendEventType::InterruptionEnded:
        // The interruption ending is not an activation: the application still has to call
        // activate(), which is also what lets it decide not to resume.
        notify([shouldResume = event.shouldResume](
                       AudioSessionListener& listener) { listener.onInterruptionEnded(shouldResume); });
        break;

      case AudioSessionBackendEventType::RouteChanged: {
        const std::lock_guard<std::mutex> guard(mLock);
        mRoute = event.currentRoute;
      }
        notify([reason = event.routeChangeReason, previous = event.previousRoute, current = event.currentRoute](
                       AudioSessionListener& listener) { listener.onRouteChanged(reason, previous, current); });
        break;

      case AudioSessionBackendEventType::AudioDeviceListChanged:
        notify([](AudioSessionListener& listener) { listener.onAudioDeviceListChanged(); });
        break;

      case AudioSessionBackendEventType::SessionDisconnected:
        changeState(AudioSessionState::Inactive);
        notify([](AudioSessionListener& listener) { listener.onSessionDisconnected(); });
        break;

      case AudioSessionBackendEventType::MediaServicesReset:
        changeState(AudioSessionState::Inactive);
        notify([](AudioSessionListener& listener) { listener.onMediaServicesReset(); });
        break;
    }
  }

  void changeState(const AudioSessionState newState) {
    const auto oldState = mState.exchange(newState, std::memory_order_acq_rel);
    if (oldState == newState) {
      return;
    }
    notify([oldState, newState](
                   AudioSessionListener& listener) { listener.onSessionStateChanged(oldState, newState); });
  }

  template<typename Callback>
  void notify(Callback callback) {
    std::vector<std::shared_ptr<AudioSessionListener>> listeners;
    {
      const std::lock_guard<std::mutex> guard(mLock);
      listeners = mListeners;
    }
    for (const auto& listener: listeners) {
      if (listener) {
        callback(*listener);
      }
    }
  }

  mutable std::mutex mLock;
  AudioSessionConfiguration mConfiguration;
  std::vector<std::shared_ptr<AudioSessionListener>> mListeners;
  std::unique_ptr<AudioSessionBackend> mBackend;
  EventDispatcher mDispatcher;
  std::atomic<AudioSessionState> mState{ AudioSessionState::Inactive };
  AudioRoute mRoute;
};

AudioSession::AudioSession() = default;

AudioSession::~AudioSession() = default;

std::shared_ptr<AudioSession> AudioSession::Create() {
  auto session = std::shared_ptr<AudioSession>(new AudioSession());
  session->mImpl = std::make_shared<Impl>();
  session->mImpl->initialize();
  return session;
}

bool AudioSession::configure(const AudioSessionConfiguration& configuration, Error** outError) {
  return mImpl->configure(configuration, outError);
}

bool AudioSession::activate(Error** outError) { return mImpl->activate(outError); }

void AudioSession::deactivate() { mImpl->deactivate(); }

AudioSessionState AudioSession::state() const { return mImpl->state(); }

AudioRoute AudioSession::currentRoute() const { return mImpl->currentRoute(); }

AudioSessionConfiguration AudioSession::configuration() const { return mImpl->configuration(); }

void AudioSession::addListener(const std::shared_ptr<AudioSessionListener>& listener) { mImpl->addListener(listener); }

void AudioSession::removeListener(const std::shared_ptr<AudioSessionListener>& listener) {
  mImpl->removeListener(listener);
}

void AudioSession::simulateInterruption(const AudioInterruptionType type, const bool shouldResume) {
  mImpl->simulateInterruption(type, shouldResume);
}

void AudioSession::simulateInterruptionEnded(const bool shouldResume) {
  mImpl->simulateInterruptionEnded(shouldResume);
}

void AudioSession::simulateRouteChange(const AudioRouteChangeReason reason, const AudioRoute& previousRoute,
        const AudioRoute& currentRoute) {
  mImpl->simulateRouteChange(reason, previousRoute, currentRoute);
}

void AudioSession::simulateAudioDeviceListChanged() {
  mImpl->simulateAudioDeviceListChanged();
}

void AudioSession::simulateSessionDisconnected() { mImpl->simulateSessionDisconnected(); }

void AudioSession::simulateMediaServicesReset() { mImpl->simulateMediaServicesReset(); }

} // namespace coral
