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

#include <coral/audio/AudioDevices.h>

#include <alsa/asoundlib.h>

#include <cstdlib>
#include <string>

namespace coral {

namespace {

std::vector<AudioDeviceInfo> enumerateDevices(const bool input) {
  std::vector<AudioDeviceInfo> devices;
  void** hints = nullptr;
  if (snd_device_name_hint(-1, "pcm", &hints) < 0) return devices;

  for (void** hint = hints; hint != nullptr && *hint != nullptr; ++hint) {
    char* name = snd_device_name_get_hint(*hint, "NAME");
    char* description = snd_device_name_get_hint(*hint, "DESC");
    char* direction = snd_device_name_get_hint(*hint, "IOID");
    if (name == nullptr) {
      std::free(name);
      std::free(description);
      std::free(direction);
      continue;
    }
    const std::string id = name;
    const std::string directionValue = direction != nullptr ? direction : "";
    const bool isInput = directionValue == "Input";
    const bool isOutput = directionValue == "Output";
    if ((input && isOutput) || (!input && isInput)) {
      std::free(name);
      std::free(description);
      std::free(direction);
      continue;
    }
    AudioDeviceInfo info;
    info.id = id;
    info.name = description != nullptr && *description != '\0' ? description : id;
    // The ALSA `default` plugin is the route the application uses when no endpoint is selected.
    info.isDefault = id == "default" || id == "sysdefault";
    if (!info.id.empty()) devices.push_back(std::move(info));
    std::free(name);
    std::free(description);
    std::free(direction);
  }
  snd_device_name_free_hint(hints);
  return devices;
}

} // namespace anonymous

std::vector<AudioDeviceInfo> enumerateAudioOutputDevices() {
  return enumerateDevices(false);
}

std::vector<AudioDeviceInfo> enumerateAudioInputDevices() {
  return enumerateDevices(true);
}

} // namespace coral
