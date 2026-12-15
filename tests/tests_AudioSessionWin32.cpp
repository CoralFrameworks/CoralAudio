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

// =============================================================
//  tests_AudioSessionWin32.cpp
//
//  Exercises the Windows AudioSession backend against the real
//  endpoints of the machine it runs on:
//    - the session-disconnect mapping is pure and covers every
//      AudioSessionDisconnectReason the platform defines
//    - activate() observes the default endpoint and reports its
//      route, deactivate() releases it, and both are repeatable
//    - a default-endpoint change is reported as
//      DefaultDeviceChanged (CORAL_TEST_WIN32_ROUTING=1)
//    - an exclusive-mode client disconnects the shared session
//      (CORAL_TEST_WIN32_EXCLUSIVE=1)
//
//  The two sections that change the machine's audio state are
//  opt-in: the default-device section restores the endpoint it
//  found, and the exclusive section briefly takes the default
//  endpoint away from every other application. Run them on a
//  local machine, not on a shared build agent.
//
//  A machine without the endpoint a section needs reports SKIP
//  and the run still succeeds.
// =============================================================

#if !defined(_WIN32)

#include <cstdio>

int main() {
  std::printf("tests_AudioSessionWin32: SKIP (Windows only)\n");
  return 0;
}

#else

#include <coral/audio/AudioBuffer.h>
#include <coral/audio/AudioDevices.h>
#include <coral/audio/AudioEngine.h>
#include <coral/audio/AudioFormat.h>
#include <coral/audio/AudioMixerNode.h>
#include <coral/audio/AudioPlaybackCoordinator.h>
#include <coral/audio/AudioPlayerNode.h>
#include <coral/audio/AudioSession.h>

#include "platform/win32/AudioSessionWin32Events.h"

#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace coral;

namespace {

int gChecks = 0;
int gFailures = 0;
int gSkips = 0;

void check(const bool condition, const std::string& what) {
  ++gChecks;
  if (condition) {
    std::printf("  ok   %s\n", what.c_str());
  } else {
    ++gFailures;
    std::printf("  FAIL %s\n", what.c_str());
  }
}

void skip(const std::string& what) {
  ++gSkips;
  std::printf("  SKIP %s\n", what.c_str());
}

void section(const char* title) { std::printf("\n== %s ==\n", title); }

template<typename Predicate>
bool waitFor(const Predicate& predicate, const int timeoutMillis = 3000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMillis);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return predicate();
}

bool environmentFlag(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0' && value[0] != '0';
}

class Recorder final : public AudioSessionListener {
  public:
  void onInterruptionBegan(AudioInterruptionType type) override {
    mLastInterruptionType = static_cast<int>(type);
    ++mInterruptions;
  }
  void onInterruptionEnded(bool /* shouldResume */) override { ++mInterruptionEnds; }

  void onRouteChanged(const AudioRouteChangeReason reason, const AudioRoute& /* previousRoute */,
          const AudioRoute& currentRoute) override {
    {
      const std::lock_guard<std::mutex> guard(mRouteMutex);
      mLastReason = reason;
      mLastRoute = currentRoute;
    }
    ++mRouteChanges;
  }

  void onSessionDisconnected() override { ++mDisconnects; }

  void onMediaServicesReset() override { ++mResets; }

  void onSessionStateChanged(coral::AudioSessionState /* oldState */,
          coral::AudioSessionState /* newState */) override {
    ++mStateChanges;
  }

  [[nodiscard]] int routeChanges() const { return mRouteChanges.load(); }
  [[nodiscard]] int disconnects() const { return mDisconnects.load(); }
  [[nodiscard]] int resets() const { return mResets.load(); }
  [[nodiscard]] int stateChanges() const { return mStateChanges.load(); }
  [[nodiscard]] int interruptions() const { return mInterruptions.load(); }
  [[nodiscard]] int interruptionEnds() const { return mInterruptionEnds.load(); }
  [[nodiscard]] int lastInterruptionType() const { return mLastInterruptionType.load(); }

  [[nodiscard]] AudioRouteChangeReason lastReason() const {
    const std::lock_guard<std::mutex> guard(mRouteMutex);
    return mLastReason;
  }

  [[nodiscard]] AudioRoute lastRoute() const {
    const std::lock_guard<std::mutex> guard(mRouteMutex);
    return mLastRoute;
  }

  private:
  std::atomic<int> mInterruptions{ 0 };
  std::atomic<int> mInterruptionEnds{ 0 };
  std::atomic<int> mLastInterruptionType{ 0 };
  std::atomic<int> mRouteChanges{ 0 };
  std::atomic<int> mDisconnects{ 0 };
  std::atomic<int> mResets{ 0 };
  std::atomic<int> mStateChanges{ 0 };
  mutable std::mutex mRouteMutex;
  AudioRouteChangeReason mLastReason = AudioRouteChangeReason::Unknown;
  AudioRoute mLastRoute;
};

// -------------------------------------------------------------------------------------------------
//  Helpers for the real-endpoint sections
// -------------------------------------------------------------------------------------------------

AudioFormat makeTestFormat() { return AudioFormat::InitStandardFormatWithSampleRate(48000, 2).value(); }

std::unique_ptr<AudioPCMBuffer> makeSilentBuffer(const AudioFormat& format, const AudioFrameCount frames) {
  auto buffer = AudioPCMBuffer::InitWithPCMFormat(format, frames);
  if (buffer != nullptr) {
    auto* const* channels = buffer->floatChannelData();
    const auto channelCount = format.getChannelCount();
    const auto stride = buffer->getStride();
    for (uint32_t channel = 0; channel < channelCount; ++channel) {
      std::fill_n(channels[channel], static_cast<size_t>(frames) * stride, 0.0F);
    }
    buffer->setFrameLength(frames);
  }
  return buffer;
}

/**
 * Counts the prepare() the engine runs. recover() stops, prepares and starts, so a prepare while
 * the coordinator stays Playing is the observable proof that the real stream was reopened.
 */
class ReopenProbe final : public AudioEngine::Listener {
  public:
  void onEngineStateChanged(AudioEngine::State /* oldState */, const AudioEngine::State newState) override {
    if (newState == AudioEngine::State::Prepared) {
      ++mPrepares;
    }
  }

  [[nodiscard]] int prepares() const { return mPrepares.load(); }

  private:
  std::atomic<int> mPrepares{ 0 };
};

bool createEnumerator(Microsoft::WRL::ComPtr<IMMDeviceEnumerator>* out) {
  const HRESULT result =
          ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(out->GetAddressOf()));
  return SUCCEEDED(result) && *out != nullptr;
}

std::wstring defaultEndpointId(IMMDeviceEnumerator* enumerator, const EDataFlow flow, const ERole role) {
  Microsoft::WRL::ComPtr<IMMDevice> device;
  if (enumerator == nullptr || FAILED(enumerator->GetDefaultAudioEndpoint(flow, role, device.GetAddressOf()))) {
    return {};
  }
  LPWSTR id = nullptr;
  if (FAILED(device->GetId(&id)) || id == nullptr) {
    return {};
  }
  std::wstring result = id;
  ::CoTaskMemFree(id);
  return result;
}

std::vector<std::wstring> activeRenderEndpoints(IMMDeviceEnumerator* enumerator) {
  std::vector<std::wstring> result;
  if (enumerator == nullptr) {
    return result;
  }
  Microsoft::WRL::ComPtr<IMMDeviceCollection> collection;
  if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.GetAddressOf()))) {
    return result;
  }
  UINT count = 0;
  if (FAILED(collection->GetCount(&count))) {
    return result;
  }
  for (UINT index = 0; index < count; ++index) {
    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(collection->Item(index, device.GetAddressOf()))) {
      continue;
    }
    LPWSTR id = nullptr;
    if (SUCCEEDED(device->GetId(&id)) && id != nullptr) {
      result.emplace_back(id);
      ::CoTaskMemFree(id);
    }
  }
  return result;
}

/**
 * The interface the Windows Sound control panel uses to change the default endpoint. It is not
 * documented in the SDK, so it is declared here and only used by the opt-in routing section; when
 * the object cannot be created the section is skipped, not failed.
 */
struct IPolicyConfig : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
  virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, struct DeviceShareMode*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, struct DeviceShareMode*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

const CLSID kPolicyConfigClient = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9 } };
const IID kIPolicyConfig = { 0xf8679f50, 0x850a, 0x41cf, { 0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8 } };

Microsoft::WRL::ComPtr<IPolicyConfig> createPolicyConfig() {
  Microsoft::WRL::ComPtr<IPolicyConfig> policy;
  const HRESULT result = ::CoCreateInstance(kPolicyConfigClient, nullptr, CLSCTX_ALL, kIPolicyConfig,
          reinterpret_cast<void**>(policy.GetAddressOf()));
  return SUCCEEDED(result) ? policy : nullptr;
}

/** Puts the endpoint the section found back, even when a check in between fails. */
class DefaultEndpointGuard {
  public:
  DefaultEndpointGuard(Microsoft::WRL::ComPtr<IPolicyConfig> policy, std::wstring original)
          : mPolicy(std::move(policy)),
            mOriginal(std::move(original)) {}

  ~DefaultEndpointGuard() {
    if (mPolicy != nullptr && !mOriginal.empty()) {
      mPolicy->SetDefaultEndpoint(mOriginal.c_str(), eConsole);
    }
  }

  DefaultEndpointGuard(const DefaultEndpointGuard&) = delete;
  DefaultEndpointGuard& operator=(const DefaultEndpointGuard&) = delete;

  private:
  Microsoft::WRL::ComPtr<IPolicyConfig> mPolicy;
  std::wstring mOriginal;
};

// -------------------------------------------------------------------------------------------------
//  Sections
// -------------------------------------------------------------------------------------------------

void testDeviceEnumerationAndSelection() {
  section("WASAPI endpoints enumerate and I/O nodes retain a selected endpoint");

  const auto outputs = enumerateAudioOutputDevices();
  const auto inputs = enumerateAudioInputDevices();
  std::printf("       output endpoints=%zu input endpoints=%zu\n", outputs.size(), inputs.size());

  const auto checkList = [](const std::vector<AudioDeviceInfo>& devices, const std::string& kind) {
    if (devices.empty()) {
      skip("no active " + kind + " endpoint is available");
      return;
    }
    bool valid = true;
    bool unique = true;
    int defaults = 0;
    for (size_t index = 0; index < devices.size(); ++index) {
      valid = valid && !devices[index].id.empty() && !devices[index].name.empty();
      defaults += devices[index].isDefault ? 1 : 0;
      for (size_t previous = 0; previous < index; ++previous) {
        if (devices[index].id == devices[previous].id) {
          unique = false;
        }
      }
    }
    check(valid, kind + " endpoints have non-empty ids and names");
    check(unique, kind + " endpoint ids are unique");
    check(defaults <= 1, kind + " endpoints mark at most one default");
    if (defaults == 1) {
      check(devices.front().isDefault, kind + " list puts the default endpoint first");
    }
  };
  checkList(outputs, "output");
  checkList(inputs, "input");

  auto engine = AudioEngine::Create();
  if (engine == nullptr) {
    skip("the AudioEngine could not be created");
    return;
  }
  const auto outputNode = engine->outputNode();
  const auto inputNode = engine->inputNode();
  if (outputNode == nullptr || inputNode == nullptr) {
    skip("the AudioEngine did not create its I/O nodes");
  } else {
    const std::string outputId = outputs.empty() ? "coral-test-output" : outputs.front().id;
    const std::string inputId = inputs.empty() ? "coral-test-input" : inputs.front().id;
    outputNode->setDeviceId(outputId);
    inputNode->setDeviceId(inputId);
    check(outputNode->getDeviceId() == outputId, "the output node retains its selected endpoint id");
    check(inputNode->getDeviceId() == inputId, "the input node retains its selected endpoint id");
  }
  AudioEngine::Destroy(engine);
}

void testMapping() {
  section("Session-disconnect reasons map to the platform-independent events");

  const auto mapping = [](const AudioSessionDisconnectReason reason) {
    return win32::mapSessionDisconnectReason(reason);
  };

  check(mapping(DisconnectReasonDeviceRemoval).type == AudioSessionBackendEventType::SessionDisconnected,
          "a removed endpoint is reported as a session disconnect");
  check(mapping(DisconnectReasonFormatChanged).type == AudioSessionBackendEventType::SessionDisconnected,
          "a format change is reported as a session disconnect");
  check(mapping(DisconnectReasonSessionLogoff).type == AudioSessionBackendEventType::SessionDisconnected,
          "a WTS logoff is reported as a session disconnect");
  check(mapping(DisconnectReasonSessionDisconnected).type == AudioSessionBackendEventType::SessionDisconnected,
          "a WTS disconnect is reported as a session disconnect");
  check(mapping(DisconnectReasonExclusiveModeOverride).type == AudioSessionBackendEventType::SessionDisconnected,
          "an exclusive-mode override is reported as a session disconnect");
  check(mapping(DisconnectReasonServerShutdown).type == AudioSessionBackendEventType::MediaServicesReset,
          "an audio-service shutdown is reported as a media-services reset");

  const auto duck = win32::makeDuckingEvent(true);
  check(duck.type == AudioSessionBackendEventType::InterruptionBegan, "a duck starts an interruption");
  check(duck.interruptionType == AudioInterruptionType::TransientCanDuck, "a duck is reported as TransientCanDuck");

  const auto unduck = win32::makeDuckingEvent(false);
  check(unduck.type == AudioSessionBackendEventType::InterruptionEnded, "an unduck ends the interruption");
  check(unduck.shouldResume, "an unduck carries the resume hint");
}

void testLifecycle() {
  section("Activation observes the default endpoint and is repeatable");

  auto session = AudioSession::Create();
  auto recorder = std::make_shared<Recorder>();
  session->addListener(recorder);

  check(session->state() == coral::AudioSessionState::Inactive, "a new session is inactive");

  Error* error = nullptr;
  check(session->configure(AudioSessionConfiguration{}, &error), "configure succeeds");
  delete error;
  error = nullptr;

  const bool activated = session->activate(&error);
  check(activated, "activate observes the default endpoint");
  if (!activated) {
    skip(std::string("no default playback endpoint (") +
            (error != nullptr ? error->failureReason : std::string("no error")) + ")");
    delete error;
    session->removeListener(recorder);
    return;
  }
  delete error;
  error = nullptr;

  check(session->state() == coral::AudioSessionState::Active, "the session is active");
  check(recorder->stateChanges() >= 1, "activation reports a state change");

  const AudioRoute route = session->currentRoute();
  if (route.name.empty()) {
    skip("the default endpoint did not report a friendly name");
  } else {
    check(true, "currentRoute() reports the default endpoint: " + route.name);
  }

  session->deactivate();
  check(session->state() == coral::AudioSessionState::Inactive, "deactivate returns the session to inactive");

  check(session->activate(&error), "the session activates again");
  delete error;
  check(session->state() == coral::AudioSessionState::Active, "the second activation is active");
  check(!session->currentRoute().name.empty(), "the second activation reports a route");

  session->deactivate();
  session->removeListener(recorder);
}

void testCustomDuckingRegistration() {
  section("customDucking registers the communication-ducking observer");

  auto session = AudioSession::Create();
  AudioSessionConfiguration configuration;
  configuration.customDucking = true;

  Error* error = nullptr;
  check(session->configure(configuration, &error), "configure accepts customDucking");
  delete error;
  error = nullptr;

  const bool activated = session->activate(&error);
  check(activated, "activate with customDucking succeeds");
  if (activated) {
    check(session->state() == coral::AudioSessionState::Active,
            "the session is active with the ducking observer registered");
    session->deactivate();
    check(session->state() == coral::AudioSessionState::Inactive, "deactivate restores the system ducking");
  } else {
    skip(std::string("no default playback endpoint (") +
            (error != nullptr ? error->failureReason : std::string("no error")) + ")");
  }
  delete error;
}

void testCoordinatorReopensRealStream() {
  section("The coordinator reopens a real WASAPI stream");

  const auto format = makeTestFormat();
  auto engine = AudioEngine::Create();
  const auto mixer = engine->mainMixerNode();
  const auto player = std::make_shared<AudioPlayerNode>();
  engine->attachNode(player);
  engine->connect(player, mixer, format);
  player->scheduleBuffer(makeSilentBuffer(format, 1024), std::nullopt, AudioPlayerNode::BufferOptions::kBufferLoops,
          AudioPlayerNode::CompletionCallbackType::kRendered, nullptr);
  player->prepare(1024);

  auto session = AudioSession::Create();
  Error* error = nullptr;
  session->configure(AudioSessionConfiguration{}, &error);
  delete error;
  error = nullptr;

  auto recorder = std::make_shared<Recorder>();
  session->addListener(recorder);
  auto coordinator = AudioPlaybackCoordinator::Create(session, engine, mixer, player);
  auto probe = std::make_shared<ReopenProbe>();
  engine->addListener(probe);

  Error* playError = nullptr;
  const bool playing = coordinator->play(&playError);
  check(playing, "the coordinator starts the real WASAPI stream");
  delete playError;
  playError = nullptr;

  if (!playing) {
    skip("the real playback engine could not start");
  } else {
    coordinator->pause();
    check(coordinator->state() == AudioPlaybackCoordinator::State::Paused, "pause pauses the real playback");

    const int preparesBefore = probe->prepares();
    const int routesBefore = recorder->routeChanges();
    session->simulateRouteChange(AudioRouteChangeReason::DefaultDeviceChanged);
    check(waitFor([&] { return recorder->routeChanges() > routesBefore; }),
            "the paused session receives the default device change");
    check(coordinator->state() == AudioPlaybackCoordinator::State::Paused,
            "the default change does not resume the paused coordinator");

    Error* resumeError = nullptr;
    check(coordinator->play(&resumeError), "play after the pending default change succeeds");
    delete resumeError;
    resumeError = nullptr;
    check(waitFor([&] { return probe->prepares() > preparesBefore; }, 5000), "the engine reopens the real stream");
    check(coordinator->state() == AudioPlaybackCoordinator::State::Playing,
            "the coordinator is Playing after the real reopen");
    check(engine->isRunning(), "the real engine runs after the reopen");
    check(player->isPlaying(), "the real player runs after the reopen");
  }

  coordinator->stop();
  engine->removeListener(probe);
  session->removeListener(recorder);
  coordinator.reset();
  AudioEngine::Destroy(engine);
}

void testDefaultDeviceChange() {
  section("A default-endpoint change is reported as DefaultDeviceChanged");

  if (!environmentFlag("CORAL_TEST_WIN32_ROUTING")) {
    skip("set CORAL_TEST_WIN32_ROUTING=1 to change the default endpoint");
    return;
  }

  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
  if (!createEnumerator(&enumerator)) {
    skip("the MMDevice enumerator could not be created");
    return;
  }

  const std::wstring original = defaultEndpointId(enumerator.Get(), eRender, eConsole);
  const std::vector<std::wstring> endpoints = activeRenderEndpoints(enumerator.Get());
  if (original.empty() || endpoints.size() < 2) {
    skip("at least two active playback endpoints are needed");
    return;
  }

  std::wstring replacement;
  for (const auto& endpoint: endpoints) {
    if (_wcsicmp(endpoint.c_str(), original.c_str()) != 0) {
      replacement = endpoint;
      break;
    }
  }
  if (replacement.empty()) {
    skip("no playback endpoint other than the current default was found");
    return;
  }

  const auto policy = createPolicyConfig();
  if (policy == nullptr) {
    skip("the policy-config object could not be created");
    return;
  }

  auto session = AudioSession::Create();
  auto recorder = std::make_shared<Recorder>();
  session->addListener(recorder);

  Error* error = nullptr;
  session->configure(AudioSessionConfiguration{}, &error);
  delete error;
  error = nullptr;

  if (!session->activate(&error)) {
    skip("the session could not observe the default endpoint");
    delete error;
    session->removeListener(recorder);
    return;
  }
  delete error;
  error = nullptr;

  const AudioRoute before = session->currentRoute();
  const int changesBefore = recorder->routeChanges();

  DefaultEndpointGuard guard(policy, original);
  const HRESULT result = policy->SetDefaultEndpoint(replacement.c_str(), eConsole);
  if (FAILED(result)) {
    skip("SetDefaultEndpoint failed");
    session->deactivate();
    session->removeListener(recorder);
    return;
  }

  check(waitFor([&] { return recorder->routeChanges() > changesBefore; }),
          "the session reports a route change for the new default endpoint");
  check(recorder->lastReason() == AudioRouteChangeReason::DefaultDeviceChanged,
          "the route change carries DefaultDeviceChanged");
  check(!recorder->lastRoute().name.empty(), "the reported route has a name");
  check(session->state() == coral::AudioSessionState::Active, "the session stays active across the change");
  if (!before.name.empty() && !recorder->lastRoute().name.empty()) {
    check(true, "the route went from '" + before.name + "' to '" + recorder->lastRoute().name + "'");
  }

  session->deactivate();
  session->removeListener(recorder);
}

void testCoordinatorFollowsDefaultDevice() {
  section("The coordinator reopens the real stream on a new default endpoint");

  if (!environmentFlag("CORAL_TEST_WIN32_ROUTING")) {
    skip("set CORAL_TEST_WIN32_ROUTING=1 to change the default endpoint");
    return;
  }

  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
  if (!createEnumerator(&enumerator)) {
    skip("the MMDevice enumerator could not be created");
    return;
  }

  const std::wstring original = defaultEndpointId(enumerator.Get(), eRender, eConsole);
  const std::vector<std::wstring> endpoints = activeRenderEndpoints(enumerator.Get());
  if (original.empty() || endpoints.size() < 2) {
    skip("at least two active playback endpoints are needed");
    return;
  }
  std::wstring replacement;
  for (const auto& endpoint: endpoints) {
    if (_wcsicmp(endpoint.c_str(), original.c_str()) != 0) {
      replacement = endpoint;
      break;
    }
  }
  if (replacement.empty()) {
    skip("no playback endpoint other than the current default was found");
    return;
  }
  const auto policy = createPolicyConfig();
  if (policy == nullptr) {
    skip("the policy-config object could not be created");
    return;
  }

  const auto format = makeTestFormat();
  auto engine = AudioEngine::Create();
  const auto mixer = engine->mainMixerNode();
  const auto player = std::make_shared<AudioPlayerNode>();
  engine->attachNode(player);
  engine->connect(player, mixer, format);
  player->scheduleBuffer(makeSilentBuffer(format, 1024), std::nullopt, AudioPlayerNode::BufferOptions::kBufferLoops,
          AudioPlayerNode::CompletionCallbackType::kRendered, nullptr);
  player->prepare(1024);

  auto session = AudioSession::Create();
  Error* error = nullptr;
  session->configure(AudioSessionConfiguration{}, &error);
  delete error;
  error = nullptr;

  auto recorder = std::make_shared<Recorder>();
  session->addListener(recorder);
  auto coordinator = AudioPlaybackCoordinator::Create(session, engine, mixer, player);
  auto probe = std::make_shared<ReopenProbe>();
  engine->addListener(probe);

  Error* playError = nullptr;
  const bool playing = coordinator->play(&playError);
  check(playing, "the coordinator starts the real engine");
  delete playError;
  playError = nullptr;

  if (!playing) {
    skip("the real playback engine could not start");
  } else {
    const int preparesBefore = probe->prepares();
    const int changesBefore = recorder->routeChanges();
    {
      DefaultEndpointGuard guard(policy, original);
      const HRESULT result = policy->SetDefaultEndpoint(replacement.c_str(), eConsole);
      if (FAILED(result)) {
        skip("SetDefaultEndpoint failed");
      } else {
        check(waitFor([&] { return probe->prepares() > preparesBefore; }, 5000),
                "the coordinator reopens the engine on the new default endpoint");
        check(waitFor([&] { return recorder->routeChanges() > changesBefore; }, 5000),
                "the session reports the default endpoint change");
        check(recorder->lastReason() == AudioRouteChangeReason::DefaultDeviceChanged,
                "the change carries DefaultDeviceChanged");
        check(coordinator->state() == AudioPlaybackCoordinator::State::Playing,
                "the coordinator keeps playing on the new endpoint");
        check(engine->isRunning(), "the engine runs on the new endpoint");
        check(player->isPlaying(), "the player runs on the new endpoint");
      }
    }
  }

  coordinator->stop();
  check(coordinator->state() == AudioPlaybackCoordinator::State::Stopped, "stop moves the coordinator to Stopped");
  engine->removeListener(probe);
  session->removeListener(recorder);
  coordinator.reset();
  AudioEngine::Destroy(engine);
}

void testExclusiveModeOverride() {
  section("An exclusive-mode client disconnects the shared session");

  if (!environmentFlag("CORAL_TEST_WIN32_EXCLUSIVE")) {
    skip("set CORAL_TEST_WIN32_EXCLUSIVE=1 to take the endpoint away from other applications");
    return;
  }

  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
  if (!createEnumerator(&enumerator)) {
    skip("the MMDevice enumerator could not be created");
    return;
  }

  Microsoft::WRL::ComPtr<IMMDevice> device;
  if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf()))) {
    skip("there is no default playback endpoint");
    return;
  }

  auto session = AudioSession::Create();
  auto recorder = std::make_shared<Recorder>();
  session->addListener(recorder);

  Error* error = nullptr;
  session->configure(AudioSessionConfiguration{}, &error);
  delete error;
  error = nullptr;
  if (!session->activate(&error)) {
    skip("the session could not observe the default endpoint");
    delete error;
    session->removeListener(recorder);
    return;
  }
  delete error;
  error = nullptr;

  // A shared-mode stream makes the default session active; without it an exclusive-mode client can
  // take the endpoint without the session manager considering the session worth disconnecting.
  Microsoft::WRL::ComPtr<IAudioClient> sharedClient;
  if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
              reinterpret_cast<void**>(sharedClient.GetAddressOf())))) {
    skip("the shared audio client could not be activated");
    session->deactivate();
    session->removeListener(recorder);
    return;
  }

  WAVEFORMATEX* format = nullptr;
  if (FAILED(sharedClient->GetMixFormat(&format)) || format == nullptr) {
    skip("the endpoint did not report a mix format");
    session->deactivate();
    session->removeListener(recorder);
    return;
  }

  const HRESULT sharedInit = sharedClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, format, nullptr);
  if (FAILED(sharedInit)) {
    skip("the shared audio client could not be initialized");
    ::CoTaskMemFree(format);
    session->deactivate();
    session->removeListener(recorder);
    return;
  }

  Microsoft::WRL::ComPtr<IAudioRenderClient> renderClient;
  if (FAILED(sharedClient->GetService(__uuidof(IAudioRenderClient),
              reinterpret_cast<void**>(renderClient.GetAddressOf())))) {
    skip("the shared render client is unavailable");
    ::CoTaskMemFree(format);
    session->deactivate();
    session->removeListener(recorder);
    return;
  }

  UINT32 bufferFrames = 0;
  if (SUCCEEDED(sharedClient->GetBufferSize(&bufferFrames)) && bufferFrames > 0) {
    BYTE* data = nullptr;
    if (SUCCEEDED(renderClient->GetBuffer(bufferFrames, &data))) {
      renderClient->ReleaseBuffer(bufferFrames, AUDCLNT_BUFFERFLAGS_SILENT);
    }
  }
  sharedClient->Start();

  Microsoft::WRL::ComPtr<IAudioClient> exclusiveClient;
  if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
              reinterpret_cast<void**>(exclusiveClient.GetAddressOf())))) {
    skip("the exclusive audio client could not be activated");
    sharedClient->Stop();
    ::CoTaskMemFree(format);
    session->deactivate();
    session->removeListener(recorder);
    return;
  }

  const HRESULT exclusiveInit =
          exclusiveClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, 1000000, 0, format, nullptr);
  if (FAILED(exclusiveInit)) {
    skip("exclusive mode is not allowed by the endpoint policy");
    sharedClient->Stop();
    ::CoTaskMemFree(format);
    session->deactivate();
    session->removeListener(recorder);
    return;
  }

  const int disconnectsBefore = recorder->disconnects();
  exclusiveClient->Start();
  check(waitFor([&] { return recorder->disconnects() > disconnectsBefore; }),
          "the exclusive-mode client disconnects the shared session");
  check(session->state() == coral::AudioSessionState::Inactive, "the disconnected session is inactive");

  exclusiveClient->Stop();
  sharedClient->Stop();
  ::CoTaskMemFree(format);

  session->deactivate();
  session->removeListener(recorder);
}

} // namespace anonymous

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  const HRESULT comResult = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE) {
    std::printf("tests_AudioSessionWin32: COM initialization failed\n");
    return 1;
  }

  std::printf("AudioSessionWin32 tests\n");
  testDeviceEnumerationAndSelection();
  testMapping();
  testLifecycle();
  testCustomDuckingRegistration();
  testCoordinatorReopensRealStream();
  testDefaultDeviceChange();
  testCoordinatorFollowsDefaultDevice();
  testExclusiveModeOverride();

  if (SUCCEEDED(comResult)) {
    ::CoUninitialize();
  }

  std::printf("\n%d checks, %d failures, %d skipped sections\n", gChecks, gFailures, gSkips);
  std::printf("%s\n", gFailures == 0 ? "tests_AudioSessionWin32: PASS" : "tests_AudioSessionWin32: FAIL");
  return gFailures == 0 ? 0 : 1;
}

#endif // _WIN32
