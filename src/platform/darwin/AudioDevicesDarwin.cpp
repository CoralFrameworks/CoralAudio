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

#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace coral {
namespace {

std::string toUtf8(CFStringRef value) {
  if (value == nullptr) return {};
  char buffer[512];
  if (CFStringGetCString(value, buffer, sizeof(buffer), kCFStringEncodingUTF8) == 0) {
    return {};
  }
  return buffer;
}

CFStringRef copyCFStringProperty(const AudioObjectID object, const AudioObjectPropertySelector selector) {
  AudioObjectPropertyAddress address{
    selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
  };
  CFStringRef value = nullptr;
  UInt32 size = sizeof(value);
  if (AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) != noErr) {
    return nullptr;
  }
  return value;
}

/** The number of channels the device exposes in @p scope, or 0 when it has no stream there. */
uint32_t channelCount(const AudioObjectID device, const AudioObjectPropertyScope scope) {
  AudioObjectPropertyAddress address{
    kAudioDevicePropertyStreamConfiguration, scope,
    kAudioObjectPropertyElementMain
  };
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList)) {
    return 0;
  }
  std::vector<std::uint8_t> storage(size);
  auto* buffers = reinterpret_cast<AudioBufferList*>(storage.data());
  if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, buffers) != noErr) {
    return 0;
  }
  uint32_t channels = 0;
  for (UInt32 index = 0; index < buffers->mNumberBuffers; ++index) {
    channels += buffers->mBuffers[index].mNumberChannels;
  }
  return channels;
}

AudioObjectID defaultDevice(const AudioObjectPropertySelector selector) {
  AudioObjectPropertyAddress address{
    selector, kAudioObjectPropertyScopeGlobal,
    kAudioObjectPropertyElementMain
  };
  AudioObjectID device = kAudioObjectUnknown;
  UInt32 size = sizeof(device);
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, &device) != noErr) {
    return kAudioObjectUnknown;
  }
  return device;
}

std::vector<AudioObjectID> allDevices() {
  AudioObjectPropertyAddress address{
    kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
  };
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr || size == 0) {
    return {};
  }
  std::vector<AudioObjectID> devices(size / sizeof(AudioObjectID));
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, devices.data()) !=
      noErr) {
    return {};
  }
  return devices;
}

std::vector<AudioDeviceInfo> enumerateDevices(const AudioObjectPropertyScope scope,
    const AudioObjectPropertySelector defaultSelector) {
  std::vector<AudioDeviceInfo> devices;
  const AudioObjectID defaultEndpoint = defaultDevice(defaultSelector);
  for (const AudioObjectID device : allDevices()) {
    if (channelCount(device, scope) == 0) {
      // A device with no stream in this direction is not an endpoint of this list.
      continue;
    }
    CFStringRef nameRef = copyCFStringProperty(device, kAudioObjectPropertyName);
    CFStringRef uidRef = copyCFStringProperty(device, kAudioDevicePropertyDeviceUID);
    AudioDeviceInfo info;
    info.name = toUtf8(nameRef);
    info.id = toUtf8(uidRef);
    if (nameRef != nullptr) CFRelease(nameRef);
    if (uidRef != nullptr) CFRelease(uidRef);
    if (info.id.empty()) {
      // The UID is what AudioStreamCoreAudio matches; a device without one can still be addressed by
      // its name, which is the second form `deviceHasNameOrUID` accepts.
      info.id = info.name;
    }
    if (info.name.empty()) {
      info.name = info.id;
    }
    if (info.id.empty()) continue;
    info.isDefault = device == defaultEndpoint;
    devices.push_back(std::move(info));
  }
  // The default endpoint first makes the settings dropdown open on the route that is already used.
  std::stable_sort(devices.begin(), devices.end(), [](const AudioDeviceInfo& left, const AudioDeviceInfo& right) {
    return left.isDefault && !right.isDefault;
  });
  return devices;
}

} // namespace anonymous

std::vector<AudioDeviceInfo> enumerateAudioOutputDevices() {
  return enumerateDevices(kAudioObjectPropertyScopeOutput, kAudioHardwarePropertyDefaultOutputDevice);
}

std::vector<AudioDeviceInfo> enumerateAudioInputDevices() {
  return enumerateDevices(kAudioObjectPropertyScopeInput, kAudioHardwarePropertyDefaultInputDevice);
}

} // namespace coral
