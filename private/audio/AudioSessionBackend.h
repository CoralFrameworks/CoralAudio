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

#ifndef CORAL_PRIVATE_AUDIO_SESSION_BACKEND_H
#define CORAL_PRIVATE_AUDIO_SESSION_BACKEND_H

#include <coral/audio/AudioSession.h>

#include <functional>
#include <memory>
#include <string>

namespace coral {

/**
 * The events a platform backend can report. The common AudioSession translates these into listener
 * calls and state transitions.
 */
enum class AudioSessionBackendEventType : uint8_t {
  InterruptionBegan,
  InterruptionEnded,
  RouteChanged,
  AudioDeviceListChanged,
  SessionDisconnected,
  MediaServicesReset,
};

struct AudioSessionBackendEvent {
  AudioSessionBackendEventType type = AudioSessionBackendEventType::MediaServicesReset;
  AudioInterruptionType interruptionType = AudioInterruptionType::Transient;
  bool shouldResume = false;
  AudioRouteChangeReason routeChangeReason = AudioRouteChangeReason::Unknown;
  AudioRoute previousRoute;
  AudioRoute currentRoute;
};

/**
 * The platform half of AudioSession. A backend owns the platform observer objects and reports
 * events through the callback it is given by the common implementation.
 *
 * Backends are created by `CreateAudioSessionBackend()` in the platform source file selected by
 * CMake. The common code never includes platform headers.
 */
class AudioSessionBackend {
  public:
  using EventCallback = std::function<void(AudioSessionBackendEvent)>;

  virtual ~AudioSessionBackend() = default;

  virtual bool configure(const AudioSessionConfiguration& configuration, std::string* outError) = 0;
  virtual bool activate(std::string* outError) = 0;
  virtual void deactivate() = 0;
  [[nodiscard]] virtual AudioRoute currentRoute() const = 0;

  void setEventCallback(EventCallback callback) { mEventCallback = std::move(callback); }

  protected:
  void emitEvent(AudioSessionBackendEvent event) {
    if (mEventCallback) {
      mEventCallback(std::move(event));
    }
  }

  private:
  EventCallback mEventCallback;
};

std::unique_ptr<AudioSessionBackend> CreateAudioSessionBackend();

} // namespace coral

#endif // CORAL_PRIVATE_AUDIO_SESSION_BACKEND_H
