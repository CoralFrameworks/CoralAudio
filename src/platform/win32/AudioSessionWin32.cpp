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

// =============================================================================
//  AudioSessionWin32.cpp
//
//  The Windows AudioSession backend. Windows has no audio-focus request: a shared-mode
//  application keeps playing next to every other application, the system attenuates it for a
//  communication stream, and an exclusive-mode client can take the endpoint away. What the
//  platform does report are two notification families, and they are what this backend turns
//  into AudioSession events:
//
//    - IAudioSessionEvents::OnSessionDisconnected: the session was disconnected because the
//      endpoint was removed, the format changed, the audio service stopped, the WTS session
//      ended, or an exclusive-mode client took the device. Every reason invalidates the
//      streams of the session, so the common layer reports a disconnect and leaves reopening
//      to the application (or to AudioPlaybackCoordinator).
//
//    - IMMNotificationClient: endpoints were added/removed/changed, or the default endpoint
//      changed. A default-endpoint change does not move an open WASAPI stream; the application
//      has to reopen it. The backend reports AudioRouteChangeReason::DefaultDeviceChanged and
//      starts observing the new endpoint.
//
//  The optional IAudioVolumeDuckNotification pair is the Windows form of a can-duck focus loss.
//  Registering for it disables the system's default attenuation, so it is only enabled by
//  AudioSessionConfiguration::customDucking and the application has to attenuate itself.
//
//  Threading
//  ---------
//  Every COM interface and every registration lives on a dedicated MTA thread. The system calls
//  the notification interfaces from its own threads; those callbacks only copy their arguments
//  and post the work to the MTA thread, which keeps COM operations in one apartment and
//  serializes them with activate()/deactivate(). currentRoute() returns the snapshot the MTA
//  thread publishes, so it is safe to call from any thread.
// =============================================================================

#include <windows.h>

#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <propsys.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include "platform/win32/AudioSessionWin32Events.h"
#include "private/audio/AudioSessionBackend.h"

#include <minilog/log.h>

#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace coral {

class AudioSessionWin32Backend;
class SessionEventSink;
class DeviceEventSink;
class DuckEventSink;

namespace {

// The property keys the route description needs. They are spelled out instead of including
// <functiondiscoverykeys_devpkey.h>: that header only declares the keys (their definitions live in
// a library this target does not otherwise link), and the Windows SDK's declaration does not match
// every SDK include order.
const PROPERTYKEY kDeviceFriendlyName = {
  { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14
};
const PROPERTYKEY kDeviceEnumeratorName = {
  { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 24
};
const PROPERTYKEY kAudioEndpointFormFactor = {
  { 0x1da5d803, 0xd492, 0x4edd, { 0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e } }, 0
};

// -------------------------------------------------------------------------------------------------
//  Small helpers
// -------------------------------------------------------------------------------------------------

std::string wideToUtf8(const wchar_t* value) {
  if (value == nullptr) {
    return {};
  }
  const int length = ::WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
  if (length <= 1) {
    return {};
  }
  std::string result(static_cast<size_t>(length), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, value, -1, result.data(), length, nullptr, nullptr);
  // The conversion wrote the terminating zero as well; the string does not own it.
  result.resize(static_cast<size_t>(length - 1));
  return result;
}

bool containsCaseInsensitive(const std::string& haystack, const char* needle) {
  if (needle == nullptr || *needle == '\0') {
    return false;
  }
  const size_t length = std::strlen(needle);
  if (haystack.size() < length) {
    return false;
  }
  for (size_t offset = 0; offset + length <= haystack.size(); ++offset) {
    bool matches = true;
    for (size_t index = 0; index < length; ++index) {
      const auto left = static_cast<unsigned char>(haystack[offset + index]);
      const auto right = static_cast<unsigned char>(needle[index]);
      if (std::tolower(left) != std::tolower(right)) {
        matches = false;
        break;
      }
    }
    if (matches) {
      return true;
    }
  }
  return false;
}

std::string readStringProperty(IPropertyStore* store, const PROPERTYKEY& key) {
  if (store == nullptr) {
    return {};
  }
  PROPVARIANT value;
  ::PropVariantInit(&value);
  std::string result;
  if (SUCCEEDED(store->GetValue(key, &value))) {
    if (value.vt == VT_LPWSTR && value.pwszVal != nullptr) {
      result = wideToUtf8(value.pwszVal);
    } else if (value.vt == VT_BSTR && value.bstrVal != nullptr) {
      result = wideToUtf8(value.bstrVal);
    }
  }
  ::PropVariantClear(&value);
  return result;
}

uint32_t readUInt32Property(IPropertyStore* store, const PROPERTYKEY& key) {
  if (store == nullptr) {
    return 0;
  }
  PROPVARIANT value;
  ::PropVariantInit(&value);
  uint32_t result = 0;
  if (SUCCEEDED(store->GetValue(key, &value)) && value.vt == VT_UI4) {
    result = value.ulVal;
  }
  ::PropVariantClear(&value);
  return result;
}

/**
 * Builds the route description of an endpoint.
 *
 * Windows exposes the friendly name and the form factor. It has no "this is Bluetooth" property:
 * the enumerator name (`BTHENUM` for the classic audio profile, `BTHHFENUM` for hands-free) and
 * the friendly name are the only signals, so the flag is a documented heuristic.
 */
AudioRoute routeForDevice(IMMDevice* device) {
  AudioRoute route;
  if (device == nullptr) {
    return route;
  }
  Microsoft::WRL::ComPtr<IPropertyStore> store;
  if (FAILED(device->OpenPropertyStore(STGM_READ, store.GetAddressOf()))) {
    return route;
  }
  route.name = readStringProperty(store.Get(), kDeviceFriendlyName);
  const std::string enumerator = readStringProperty(store.Get(), kDeviceEnumeratorName);
  const uint32_t formFactor = readUInt32Property(store.Get(), kAudioEndpointFormFactor);
  route.isHeadphones = formFactor == Headphones || formFactor == Headset;
  route.isBluetooth = containsCaseInsensitive(enumerator, "bthenum") || containsCaseInsensitive(enumerator, "bthhf") ||
                      containsCaseInsensitive(route.name, "bluetooth");
  return route;
}

std::string hresultText(const HRESULT result) { return std::to_string(static_cast<long>(result)); }

void setError(std::string* outError, const char* operation, const HRESULT result) {
  const std::string message = std::string(operation) + " failed (HRESULT " + hresultText(result) + ")";
  MINILOG_ERROR("AudioSession(Windows): {}", message);
  if (outError != nullptr) {
    *outError = message;
  }
}

// -------------------------------------------------------------------------------------------------
//  The MTA worker
// -------------------------------------------------------------------------------------------------

/**
 * A single thread that owns the COM apartment.
 *
 * The registrations must be made, and the interface pointers used, from an MTA thread: the
 * application usually calls configure()/activate() from its GUI thread, which is typically STA,
 * and notifications delivered to an STA without a message pump would stall. execute() runs a task
 * synchronously, post() queues one for the notification callbacks.
 */
class BackendWorker {
  public:
  BackendWorker()
          : mThread([this] { run(); }) {}

  ~BackendWorker() { stop(); }

  BackendWorker(const BackendWorker&) = delete;
  BackendWorker& operator=(const BackendWorker&) = delete;

  void execute(const std::function<void()>& task) {
    if (!task) {
      return;
    }
    std::promise<void> completed;
    auto completedFuture = completed.get_future();
    {
      const std::lock_guard<std::mutex> guard(mMutex);
      if (mStopping) {
        return;
      }
      mTasks.emplace_back([&completed, task] {
        try {
          task();
        } catch (...) {
          // The session must never be taken down by a task. The failure is already logged by the
          // code that ran the operation.
        }
        completed.set_value();
      });
    }
    mCondition.notify_one();
    completedFuture.wait();
  }

  void post(std::function<void()> task) {
    if (!task) {
      return;
    }
    {
      const std::lock_guard<std::mutex> guard(mMutex);
      if (mStopping) {
        return;
      }
      mTasks.push_back(std::move(task));
    }
    mCondition.notify_one();
  }

  void stop() {
    {
      const std::lock_guard<std::mutex> guard(mMutex);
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

  private:
  void run() {
    // Multithreaded: the notification callbacks run on system threads, and the registrations
    // point at objects that live in this apartment.
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
      std::function<void()> task;
      {
        std::unique_lock<std::mutex> lock(mMutex);
        mCondition.wait(lock, [this] { return mStopping || !mTasks.empty(); });
        if (mStopping && mTasks.empty()) {
          break;
        }
        task = std::move(mTasks.front());
        mTasks.pop_front();
      }
      if (task) {
        task();
      }
    }
    ::CoUninitialize();
  }

  std::mutex mMutex;
  std::condition_variable mCondition;
  std::deque<std::function<void()>> mTasks;
  bool mStopping = false;
  std::thread mThread;
};

/**
 * Keeps a notification object from calling into a backend that is being destroyed.
 *
 * The sinks hold a shared reference to the gate. The backend clears the pointer under the mutex
 * before it releases the COM registrations, and a callback that already passed the check keeps
 * the gate alive until its work runs.
 */
struct CallbackGate {
  std::mutex mutex;
  AudioSessionWin32Backend* backend = nullptr;
  std::shared_ptr<BackendWorker> worker;
};

template<typename Function>
void postToBackend(const std::shared_ptr<CallbackGate>& gate, Function function) {
  std::shared_ptr<BackendWorker> worker;
  {
    const std::lock_guard<std::mutex> guard(gate->mutex);
    if (gate->backend == nullptr || gate->worker == nullptr) {
      return;
    }
    worker = gate->worker;
  }
  worker->post([gate, function = std::move(function)]() mutable {
    const std::lock_guard<std::mutex> guard(gate->mutex);
    if (gate->backend != nullptr) {
      function(*gate->backend);
    }
  });
}

} // namespace anonymous

// =================================================================================================
//  Backend
// =================================================================================================

class AudioSessionWin32Backend final : public AudioSessionBackend {
  public:
  AudioSessionWin32Backend();
  ~AudioSessionWin32Backend() override;

  AudioSessionWin32Backend(const AudioSessionWin32Backend&) = delete;
  AudioSessionWin32Backend& operator=(const AudioSessionWin32Backend&) = delete;

  bool configure(const AudioSessionConfiguration& configuration, std::string* outError) override;
  bool activate(std::string* outError) override;
  void deactivate() override;
  [[nodiscard]] AudioRoute currentRoute() const override;

  // ----------------------------------------------------------------------------------------------
  // Notification handlers. They are posted by the COM sinks and therefore run on the worker.
  // ----------------------------------------------------------------------------------------------
  void handleSessionDisconnected(AudioSessionDisconnectReason reason);
  void handleDefaultDeviceChanged(EDataFlow flow, ERole role, const std::wstring& deviceId);
  void handleDeviceRemoved(const std::wstring& deviceId);
  void handleDeviceStateChanged(const std::wstring& deviceId, DWORD state);
  void handleDevicePropertyChanged(const std::wstring& deviceId);
  void handleDeviceListChanged();
  void handleDuckNotification(bool ducking);

  private:
  bool activateOnWorker(std::string* outError);
  void deactivateOnWorker();
  bool prepareEnumeratorOnWorker(std::string* outError);
  void releaseEnumeratorOnWorker();
  bool createSessionForDefaultEndpointOnWorker(std::string* outError);
  bool createSessionForEndpointOnWorker(const std::wstring& endpointId, std::string* outError);
  bool createSessionForDeviceOnWorker(IMMDevice* device, std::string* outError);
  void releaseSessionOnWorker();
  void applyDuckingOnWorker();
  void releaseDuckingOnWorker();
  void refreshRouteOnWorker();
  void setRouteSnapshot(const AudioRoute& route);
  void handleEndpointLost(const char* reason);
  bool endpointIsActive(const std::wstring& endpointId) const;
  bool isCurrentEndpoint(const std::wstring& endpointId) const;

  std::shared_ptr<CallbackGate> mGate;
  std::shared_ptr<BackendWorker> mWorker;

  // Worker-only state.
  AudioSessionConfiguration mConfiguration;
  EDataFlow mFlow = eRender;
  ERole mRole = eConsole;
  bool mActive = false;
  bool mInvalidated = false;
  bool mEndpointNotificationsRegistered = false;
  bool mDuckingRegistered = false;
  std::wstring mEndpointId;
  std::wstring mSessionInstanceId;
  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> mEnumerator;
  Microsoft::WRL::ComPtr<IMMDevice> mDevice;
  Microsoft::WRL::ComPtr<IAudioSessionManager2> mSessionManager;
  Microsoft::WRL::ComPtr<IAudioSessionControl> mSessionControl;
  Microsoft::WRL::ComPtr<IAudioSessionControl2> mSessionControl2;
  SessionEventSink* mSessionSink = nullptr;
  DeviceEventSink* mDeviceSink = nullptr;
  DuckEventSink* mDuckSink = nullptr;

  // The snapshot currentRoute() reads from any thread.
  mutable std::mutex mRouteMutex;
  AudioRoute mRoute;
};

// =================================================================================================
//  COM notification sinks
// =================================================================================================

class SessionEventSink final : public IAudioSessionEvents {
  public:
  explicit SessionEventSink(std::shared_ptr<CallbackGate> gate)
          : mGate(std::move(gate)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (object == nullptr) {
      return E_POINTER;
    }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioSessionEvents)) {
      *object = static_cast<IAudioSessionEvents*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(::InterlockedIncrement(&mReferenceCount)); }

  ULONG STDMETHODCALLTYPE Release() override {
    const LONG remaining = ::InterlockedDecrement(&mReferenceCount);
    if (remaining == 0) {
      delete this;
    }
    return static_cast<ULONG>(remaining);
  }

  HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR /* newDisplayName */, LPCGUID /* eventContext */) override {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR /* newIconPath */, LPCGUID /* eventContext */) override {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float /* newVolume */, BOOL /* newMute */,
          LPCGUID /* eventContext */) override {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD /* channelCount */, float[] /* newChannelVolumeArray */,
          DWORD /* changedChannel */, LPCGUID /* eventContext */) override {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID /* newGroupingParam */,
          LPCGUID /* eventContext */) override {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnStateChanged(::AudioSessionState /* newState */) override { return S_OK; }

  HRESULT STDMETHODCALLTYPE OnSessionDisconnected(const AudioSessionDisconnectReason reason) override {
    postToBackend(mGate, [reason](AudioSessionWin32Backend& backend) { backend.handleSessionDisconnected(reason); });
    return S_OK;
  }

  private:
  ~SessionEventSink() = default;

  LONG mReferenceCount{ 1 };
  std::shared_ptr<CallbackGate> mGate;
};

class DeviceEventSink final : public IMMNotificationClient {
  public:
  explicit DeviceEventSink(std::shared_ptr<CallbackGate> gate)
          : mGate(std::move(gate)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (object == nullptr) {
      return E_POINTER;
    }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
      *object = static_cast<IMMNotificationClient*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(::InterlockedIncrement(&mReferenceCount)); }

  ULONG STDMETHODCALLTYPE Release() override {
    const LONG remaining = ::InterlockedDecrement(&mReferenceCount);
    if (remaining == 0) {
      delete this;
    }
    return static_cast<ULONG>(remaining);
  }

  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR deviceId, DWORD newState) override {
    const std::wstring id = deviceId != nullptr ? deviceId : L"";
    postToBackend(mGate,
            [id, newState](AudioSessionWin32Backend& backend) {
              backend.handleDeviceStateChanged(id, newState);
              backend.handleDeviceListChanged();
            });
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR /* deviceId */) override {
    postToBackend(mGate, [](AudioSessionWin32Backend& backend) { backend.handleDeviceListChanged(); });
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR deviceId) override {
    const std::wstring id = deviceId != nullptr ? deviceId : L"";
    postToBackend(mGate, [id](AudioSessionWin32Backend& backend) {
      backend.handleDeviceRemoved(id);
      backend.handleDeviceListChanged();
    });
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR deviceId) override {
    const std::wstring id = deviceId != nullptr ? deviceId : L"";
    postToBackend(mGate, [flow, role, id](AudioSessionWin32Backend& backend) {
      backend.handleDefaultDeviceChanged(flow, role, id);
      backend.handleDeviceListChanged();
    });
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR deviceId, const PROPERTYKEY /* key */) override {
    const std::wstring id = deviceId != nullptr ? deviceId : L"";
    postToBackend(mGate, [id](AudioSessionWin32Backend& backend) {
      backend.handleDevicePropertyChanged(id);
      backend.handleDeviceListChanged();
    });
    return S_OK;
  }

  private:
  ~DeviceEventSink() = default;

  LONG mReferenceCount{ 1 };
  std::shared_ptr<CallbackGate> mGate;
};

class DuckEventSink final : public IAudioVolumeDuckNotification {
  public:
  explicit DuckEventSink(std::shared_ptr<CallbackGate> gate)
          : mGate(std::move(gate)) {}

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
    if (object == nullptr) {
      return E_POINTER;
    }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioVolumeDuckNotification)) {
      *object = static_cast<IAudioVolumeDuckNotification*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(::InterlockedIncrement(&mReferenceCount)); }

  ULONG STDMETHODCALLTYPE Release() override {
    const LONG remaining = ::InterlockedDecrement(&mReferenceCount);
    if (remaining == 0) {
      delete this;
    }
    return static_cast<ULONG>(remaining);
  }

  HRESULT STDMETHODCALLTYPE OnVolumeDuckNotification(LPCWSTR /* sessionId */,
          UINT32 /* communicationSessionCount */) override {
    postToBackend(mGate, [](AudioSessionWin32Backend& backend) { backend.handleDuckNotification(true); });
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE OnVolumeUnduckNotification(LPCWSTR /* sessionId */) override {
    postToBackend(mGate, [](AudioSessionWin32Backend& backend) { backend.handleDuckNotification(false); });
    return S_OK;
  }

  private:
  ~DuckEventSink() = default;

  LONG mReferenceCount{ 1 };
  std::shared_ptr<CallbackGate> mGate;
};

// =================================================================================================
//  Backend implementation
// =================================================================================================

AudioSessionWin32Backend::AudioSessionWin32Backend() {
  mGate = std::make_shared<CallbackGate>();
  mWorker = std::make_shared<BackendWorker>();
  mGate->worker = mWorker;
}

AudioSessionWin32Backend::~AudioSessionWin32Backend() {
  deactivate();
  if (mWorker) {
    mWorker->stop();
    const std::lock_guard<std::mutex> guard(mGate->mutex);
    mGate->worker.reset();
  }
}

bool AudioSessionWin32Backend::configure(const AudioSessionConfiguration& configuration, std::string* /* outError */) {
  mWorker->execute([this, configuration] {
    mConfiguration = configuration;
    mFlow = configuration.usage == AudioUsage::Recording ? eCapture : eRender;
    if (mActive && !mInvalidated) {
      // The ducking preference is part of the session policy, so a change after activation has to
      // be applied without reopening the session.
      applyDuckingOnWorker();
    }
  });
  return true;
}

bool AudioSessionWin32Backend::activate(std::string* outError) {
  {
    const std::lock_guard<std::mutex> guard(mGate->mutex);
    mGate->backend = this;
  }

  bool activated = false;
  mWorker->execute([this, outError, &activated] { activated = activateOnWorker(outError); });

  if (!activated) {
    const std::lock_guard<std::mutex> guard(mGate->mutex);
    if (mGate->backend == this) {
      mGate->backend = nullptr;
    }
  }
  return activated;
}

void AudioSessionWin32Backend::deactivate() {
  {
    const std::lock_guard<std::mutex> guard(mGate->mutex);
    if (mGate->backend == this) {
      mGate->backend = nullptr;
    }
  }
  if (mWorker) {
    mWorker->execute([this] { deactivateOnWorker(); });
  }
}

AudioRoute AudioSessionWin32Backend::currentRoute() const {
  const std::lock_guard<std::mutex> guard(mRouteMutex);
  return mRoute;
}

bool AudioSessionWin32Backend::activateOnWorker(std::string* outError) {
  if (mActive && !mInvalidated && mSessionControl != nullptr) {
    return true;
  }
  if (mInvalidated) {
    // The old session is gone; its objects are only released here, outside the notification
    // callback, so the COM objects can be unregistered safely.
    releaseSessionOnWorker();
    mInvalidated = false;
  }
  if (!prepareEnumeratorOnWorker(outError)) {
    return false;
  }
  if (!createSessionForDefaultEndpointOnWorker(outError)) {
    releaseEnumeratorOnWorker();
    return false;
  }
  mActive = true;
  return true;
}

void AudioSessionWin32Backend::deactivateOnWorker() {
  releaseSessionOnWorker();
  releaseEnumeratorOnWorker();
  mActive = false;
  mInvalidated = false;
  setRouteSnapshot({});
}

bool AudioSessionWin32Backend::prepareEnumeratorOnWorker(std::string* outError) {
  if (mEnumerator == nullptr) {
    const HRESULT result = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            IID_PPV_ARGS(mEnumerator.GetAddressOf()));
    if (FAILED(result)) {
      setError(outError, "CoCreateInstance(MMDeviceEnumerator)", result);
      return false;
    }
  }

  if (!mEndpointNotificationsRegistered) {
    if (mDeviceSink == nullptr) {
      mDeviceSink = new DeviceEventSink(mGate);
    }
    const HRESULT result = mEnumerator->RegisterEndpointNotificationCallback(mDeviceSink);
    if (FAILED(result)) {
      mDeviceSink->Release();
      mDeviceSink = nullptr;
      setError(outError, "IMMDeviceEnumerator::RegisterEndpointNotificationCallback", result);
      return false;
    }
    mEndpointNotificationsRegistered = true;
  }
  return true;
}

void AudioSessionWin32Backend::releaseEnumeratorOnWorker() {
  if (mEnumerator != nullptr && mEndpointNotificationsRegistered && mDeviceSink != nullptr) {
    mEnumerator->UnregisterEndpointNotificationCallback(mDeviceSink);
    mEndpointNotificationsRegistered = false;
  }
  if (mDeviceSink != nullptr) {
    mDeviceSink->Release();
    mDeviceSink = nullptr;
  }
  mEnumerator.Reset();
}

bool AudioSessionWin32Backend::createSessionForDefaultEndpointOnWorker(std::string* outError) {
  releaseSessionOnWorker();

  Microsoft::WRL::ComPtr<IMMDevice> device;
  const HRESULT result = mEnumerator->GetDefaultAudioEndpoint(mFlow, mRole, device.GetAddressOf());
  if (FAILED(result)) {
    setError(outError, mFlow == eRender ? "GetDefaultAudioEndpoint(render)" : "GetDefaultAudioEndpoint(capture)",
            result);
    return false;
  }
  if (!createSessionForDeviceOnWorker(device.Get(), outError)) {
    releaseSessionOnWorker();
    return false;
  }
  return true;
}

bool AudioSessionWin32Backend::createSessionForEndpointOnWorker(const std::wstring& endpointId, std::string* outError) {
  releaseSessionOnWorker();

  Microsoft::WRL::ComPtr<IMMDevice> device;
  const HRESULT result = mEnumerator->GetDevice(endpointId.c_str(), device.GetAddressOf());
  if (FAILED(result)) {
    setError(outError, "IMMDeviceEnumerator::GetDevice", result);
    return false;
  }
  if (!createSessionForDeviceOnWorker(device.Get(), outError)) {
    releaseSessionOnWorker();
    return false;
  }
  return true;
}

bool AudioSessionWin32Backend::createSessionForDeviceOnWorker(IMMDevice* device, std::string* outError) {
  mDevice = device;

  LPWSTR endpointId = nullptr;
  HRESULT result = device->GetId(&endpointId);
  if (FAILED(result)) {
    setError(outError, "IMMDevice::GetId", result);
    return false;
  }
  mEndpointId = endpointId != nullptr ? endpointId : L"";
  ::CoTaskMemFree(endpointId);

  result = device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
          reinterpret_cast<void**>(mSessionManager.GetAddressOf()));
  if (FAILED(result)) {
    setError(outError, "IMMDevice::Activate(IAudioSessionManager2)", result);
    return false;
  }

  // A NULL session GUID addresses the process's default session, which is the session the
  // streams opened without their own GUID join.
  result = mSessionManager->GetAudioSessionControl(nullptr, 0, mSessionControl.GetAddressOf());
  if (FAILED(result)) {
    setError(outError, "IAudioSessionManager::GetAudioSessionControl", result);
    return false;
  }

  result = mSessionControl.As(&mSessionControl2);
  if (FAILED(result)) {
    setError(outError, "IAudioSessionControl::QueryInterface(IAudioSessionControl2)", result);
    return false;
  }

  LPWSTR sessionId = nullptr;
  result = mSessionControl2->GetSessionInstanceIdentifier(&sessionId);
  if (FAILED(result)) {
    setError(outError, "IAudioSessionControl2::GetSessionInstanceIdentifier", result);
    return false;
  }
  mSessionInstanceId = sessionId != nullptr ? sessionId : L"";
  ::CoTaskMemFree(sessionId);

  if (mSessionSink == nullptr) {
    mSessionSink = new SessionEventSink(mGate);
  }
  result = mSessionControl->RegisterAudioSessionNotification(mSessionSink);
  if (FAILED(result)) {
    setError(outError, "IAudioSessionControl::RegisterAudioSessionNotification", result);
    return false;
  }

  refreshRouteOnWorker();
  applyDuckingOnWorker();
  return true;
}

void AudioSessionWin32Backend::releaseSessionOnWorker() {
  releaseDuckingOnWorker();

  if (mSessionControl != nullptr && mSessionSink != nullptr) {
    mSessionControl->UnregisterAudioSessionNotification(mSessionSink);
  }
  if (mSessionSink != nullptr) {
    mSessionSink->Release();
    mSessionSink = nullptr;
  }

  mSessionControl2.Reset();
  mSessionControl.Reset();
  mSessionManager.Reset();
  mDevice.Reset();
  mSessionInstanceId.clear();
  mEndpointId.clear();
  setRouteSnapshot({});
}

void AudioSessionWin32Backend::applyDuckingOnWorker() {
  if (!mConfiguration.customDucking) {
    releaseDuckingOnWorker();
    return;
  }
  if (mDuckingRegistered || mSessionManager == nullptr || mSessionControl2 == nullptr || mSessionInstanceId.empty()) {
    return;
  }

  if (mDuckSink == nullptr) {
    mDuckSink = new DuckEventSink(mGate);
  }

  // Registering the callback replaces the system attenuation: the application is telling Windows
  // that it handles the ducking itself.
  HRESULT result = mSessionControl2->SetDuckingPreference(TRUE);
  if (FAILED(result)) {
    MINILOG_WARN("AudioSession(Windows): SetDuckingPreference failed ({})", hresultText(result));
    mDuckSink->Release();
    mDuckSink = nullptr;
    return;
  }

  result = mSessionManager->RegisterDuckNotification(mSessionInstanceId.c_str(), mDuckSink);
  if (FAILED(result)) {
    MINILOG_WARN("AudioSession(Windows): RegisterDuckNotification failed ({})", hresultText(result));
    mSessionControl2->SetDuckingPreference(FALSE);
    mDuckSink->Release();
    mDuckSink = nullptr;
    return;
  }
  mDuckingRegistered = true;
}

void AudioSessionWin32Backend::releaseDuckingOnWorker() {
  if (mDuckingRegistered) {
    if (mSessionManager != nullptr && mDuckSink != nullptr && !mSessionInstanceId.empty()) {
      mSessionManager->UnregisterDuckNotification(mDuckSink);
    }
    if (mSessionControl2 != nullptr) {
      // Hand the stream back to the system attenuation the configuration opted out of.
      mSessionControl2->SetDuckingPreference(FALSE);
    }
    mDuckingRegistered = false;
  }
  if (mDuckSink != nullptr) {
    mDuckSink->Release();
    mDuckSink = nullptr;
  }
}

void AudioSessionWin32Backend::refreshRouteOnWorker() {
  AudioRoute route;
  if (mDevice != nullptr) {
    route = routeForDevice(mDevice.Get());
  }
  setRouteSnapshot(route);
}

void AudioSessionWin32Backend::setRouteSnapshot(const AudioRoute& route) {
  const std::lock_guard<std::mutex> guard(mRouteMutex);
  mRoute = route;
}

void AudioSessionWin32Backend::handleSessionDisconnected(const AudioSessionDisconnectReason reason) {
  if (!mActive || mInvalidated) {
    return;
  }
  mInvalidated = true;
  setRouteSnapshot({});
  MINILOG_WARN("AudioSession(Windows): the audio session was disconnected (reason {})", static_cast<int32_t>(reason));
  emitEvent(win32::mapSessionDisconnectReason(reason));
}

void AudioSessionWin32Backend::handleDefaultDeviceChanged(const EDataFlow flow, const ERole role,
        const std::wstring& deviceId) {
  if (!mActive || mInvalidated) {
    return;
  }
  if (flow != mFlow || role != mRole) {
    return;
  }
  if (deviceId.empty()) {
    handleEndpointLost("the default endpoint disappeared");
    return;
  }
  if (isCurrentEndpoint(deviceId)) {
    return;
  }

  // The default usually changes because the old endpoint was removed. In that case the session is
  // invalid and the application has to rebuild, so it is reported as a disconnect rather than as a
  // route the engine could simply reopen.
  if (!endpointIsActive(mEndpointId)) {
    handleEndpointLost("the previous default endpoint is no longer active");
    return;
  }

  const AudioRoute previousRoute = currentRoute();
  if (!createSessionForEndpointOnWorker(deviceId, nullptr)) {
    handleEndpointLost("the new default endpoint could not be opened");
    return;
  }

  AudioSessionBackendEvent event;
  event.type = AudioSessionBackendEventType::RouteChanged;
  event.routeChangeReason = AudioRouteChangeReason::DefaultDeviceChanged;
  event.previousRoute = previousRoute;
  event.currentRoute = currentRoute();
  emitEvent(event);

  MINILOG_DEBUG("AudioSession(Windows): the default endpoint changed to {}", event.currentRoute.name);
}

void AudioSessionWin32Backend::handleDeviceRemoved(const std::wstring& deviceId) {
  if (!mActive || mInvalidated) {
    return;
  }
  if (!isCurrentEndpoint(deviceId)) {
    return;
  }
  handleEndpointLost("the audio endpoint was removed");
}

void AudioSessionWin32Backend::handleDeviceStateChanged(const std::wstring& deviceId, const DWORD state) {
  if (state == DEVICE_STATE_ACTIVE) {
    return;
  }
  handleDeviceRemoved(deviceId);
}

void AudioSessionWin32Backend::handleDevicePropertyChanged(const std::wstring& deviceId) {
  if (!mActive || mInvalidated || !isCurrentEndpoint(deviceId)) {
    return;
  }
  // The friendly name or the form factor changed; keep the snapshot current without reporting a
  // route change, because the endpoint itself did not change.
  refreshRouteOnWorker();
}

void AudioSessionWin32Backend::handleDeviceListChanged() {
  if (!mActive) {
    return;
  }
  AudioSessionBackendEvent event;
  event.type = AudioSessionBackendEventType::AudioDeviceListChanged;
  emitEvent(event);
}

void AudioSessionWin32Backend::handleDuckNotification(const bool ducking) {
  if (!mActive || mInvalidated || !mConfiguration.customDucking) {
    return;
  }
  emitEvent(win32::makeDuckingEvent(ducking));
}

void AudioSessionWin32Backend::handleEndpointLost(const char* reason) {
  if (!mActive || mInvalidated) {
    return;
  }
  mInvalidated = true;
  setRouteSnapshot({});

  MINILOG_WARN("AudioSession(Windows): {}", reason);

  AudioSessionBackendEvent event;
  event.type = AudioSessionBackendEventType::SessionDisconnected;
  emitEvent(event);
}

bool AudioSessionWin32Backend::endpointIsActive(const std::wstring& endpointId) const {
  if (endpointId.empty() || mEnumerator == nullptr) {
    return false;
  }
  Microsoft::WRL::ComPtr<IMMDevice> device;
  if (FAILED(mEnumerator->GetDevice(endpointId.c_str(), device.GetAddressOf()))) {
    return false;
  }
  DWORD state = 0;
  return SUCCEEDED(device->GetState(&state)) && state == DEVICE_STATE_ACTIVE;
}

bool AudioSessionWin32Backend::isCurrentEndpoint(const std::wstring& endpointId) const {
  return !mEndpointId.empty() && _wcsicmp(mEndpointId.c_str(), endpointId.c_str()) == 0;
}

std::unique_ptr<AudioSessionBackend> CreateAudioSessionBackend() {
  return std::make_unique<AudioSessionWin32Backend>();
}

} // namespace coral
