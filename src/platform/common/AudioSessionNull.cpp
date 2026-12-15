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

#include "private/audio/AudioSessionBackend.h"

namespace coral {

namespace {

/**
 * Desktop platforms without an audio focus model (macOS and Linux). They accept the session
 * policy and report no platform events. The manual simulate* hooks on AudioSession still work,
 * which is enough to test the state machine.
 *
 * Windows is not in this list: AudioSessionWin32.cpp implements the WASAPI session and endpoint
 * notifications.
 */
class AudioSessionNullBackend final : public AudioSessionBackend {
  public:
  bool configure(const AudioSessionConfiguration& configuration, std::string* /* outError */) override {
    mConfiguration = configuration;
    return true;
  }

  bool activate(std::string* /* outError */) override {
    mActive = true;
    return true;
  }

  void deactivate() override { mActive = false; }

  [[nodiscard]] AudioRoute currentRoute() const override { return {}; }

  private:
  AudioSessionConfiguration mConfiguration;
  bool mActive = false;
};

} // namespace anonymous

std::unique_ptr<AudioSessionBackend> CreateAudioSessionBackend() { return std::make_unique<AudioSessionNullBackend>(); }

} // namespace coral
