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

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <initguid.h>
#include <mmdeviceapi.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propsys.h>
#include <wrl/client.h>

#include <algorithm>
#include <string>

namespace coral {

namespace {

std::string toUtf8(const wchar_t* value) {
  if (value == nullptr || *value == L'\0') return {};
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
  if (bytes <= 1) return {};
  std::string result(static_cast<std::size_t>(bytes), '\0');
  WideCharToMultiByte(CP_UTF8, 0, value, -1, result.data(), bytes, nullptr, nullptr);
  result.resize(static_cast<std::size_t>(bytes - 1));
  return result;
}

class ComScope final {
public:
  ComScope() {
    const HRESULT result = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    needsUninitialize = result == S_OK || result == S_FALSE;
  }

  ~ComScope() {
    if (needsUninitialize) ::CoUninitialize();
  }

private:
  bool needsUninitialize = false;
};

std::vector<AudioDeviceInfo> enumerateEndpoints(const EDataFlow flow) {
  std::vector<AudioDeviceInfo> devices;
  const ComScope com;
  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
  if (FAILED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
    IID_PPV_ARGS(enumerator.GetAddressOf())))) {
    return devices;
  }

  std::wstring defaultId;
  Microsoft::WRL::ComPtr<IMMDevice> defaultDevice;
  if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, defaultDevice.GetAddressOf()))) {
    LPWSTR id = nullptr;
    if (SUCCEEDED(defaultDevice->GetId(&id)) && id != nullptr) {
      defaultId = id;
      ::CoTaskMemFree(id);
    }
  }

  Microsoft::WRL::ComPtr<IMMDeviceCollection> collection;
  if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, collection.GetAddressOf()))) {
    return devices;
  }

  UINT count = 0;
  if (FAILED(collection->GetCount(&count))) return devices;
  for (UINT index = 0; index < count; ++index) {
    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(collection->Item(index, device.GetAddressOf()))) continue;

    LPWSTR id = nullptr;
    if (FAILED(device->GetId(&id)) || id == nullptr) continue;
    AudioDeviceInfo info;
    info.id = toUtf8(id);
    info.isDefault = defaultId == id;
    ::CoTaskMemFree(id);
    if (info.id.empty()) continue;

    Microsoft::WRL::ComPtr<IPropertyStore> properties;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, properties.GetAddressOf()))) {
      PROPVARIANT value;
      ::PropVariantInit(&value);
      if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &value)) &&
          value.vt == VT_LPWSTR) {
        info.name = toUtf8(value.pwszVal);
      }
      ::PropVariantClear(&value);
    }
    if (info.name.empty()) {
      info.name = (flow == eRender ? "Audio output " : "Audio input ") + std::to_string(index + 1);
    }
    devices.push_back(std::move(info));
  }
  // The default endpoint first makes a settings list open on the route that is already used.
  std::stable_sort(devices.begin(), devices.end(),
    [](const AudioDeviceInfo& left, const AudioDeviceInfo& right) {
      return left.isDefault && !right.isDefault;
    });
  return devices;
}

} // namespace anonymous

std::vector<AudioDeviceInfo> enumerateAudioOutputDevices() {
  return enumerateEndpoints(eRender);
}

std::vector<AudioDeviceInfo> enumerateAudioInputDevices() {
  return enumerateEndpoints(eCapture);
}

} // namespace coral
