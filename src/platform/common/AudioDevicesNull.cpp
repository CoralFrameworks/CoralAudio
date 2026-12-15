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

namespace coral {

/**
 * The endpoint list is a platform facility. A platform without an implementation keeps the default
 * route and reports no selectable endpoints.
 */
std::vector<AudioDeviceInfo> enumerateAudioOutputDevices() {
  return {};
}

std::vector<AudioDeviceInfo> enumerateAudioInputDevices() {
  return {};
}

} // namespace coral
