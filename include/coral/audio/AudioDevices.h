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

#ifndef CORAL_AUDIO_AUDIO_DEVICES_H
#define CORAL_AUDIO_AUDIO_DEVICES_H

#include <string>
#include <vector>

namespace coral {

/** One platform audio endpoint that a playback or capture stream can be opened on. */
struct AudioDeviceInfo {
  /** Stable platform identifier, used to open the stream on this endpoint. */
  std::string id;
  /** Human-readable endpoint name. */
  std::string name;
  /** Whether this endpoint is the platform's default endpoint for its direction. */
  bool isDefault = false;
};

/**
 * Lists the active output endpoints.
 *
 * An empty id selects the platform default route. Windows implements this through WASAPI's
 * `IMMDeviceEnumerator`; platforms whose backend does not expose an endpoint list return an empty
 * vector and keep the platform default route. Enumeration is a control-thread operation, not
 * something to call from an audio callback.
 */
[[nodiscard]] std::vector<AudioDeviceInfo> enumerateAudioOutputDevices();

/**
 * Lists the active capture (input) endpoints.
 *
 * The returned ids can be passed to {@link AudioRecorder::setInputDevice} and
 * {@link AudioInputNode::setDeviceId}. Like the output list, this is a control-thread operation;
 * an empty vector means the platform has no capture endpoint or does not expose an endpoint list.
 */
[[nodiscard]] std::vector<AudioDeviceInfo> enumerateAudioInputDevices();

} // namespace coral

#endif // CORAL_AUDIO_AUDIO_DEVICES_H
