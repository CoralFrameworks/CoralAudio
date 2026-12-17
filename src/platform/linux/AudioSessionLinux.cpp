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

/**
 * @file AudioSessionLinux.cpp
 *
 * The Linux AudioSession backend.
 *
 * Desktop Linux has no process-wide audio focus service comparable to iOS AVAudioSession or
 * Android's AudioFocusRequest, so this backend does not invent an interruption. It provides the
 * part of the session contract Linux does have: the output/input route derived from the ALSA PCM
 * devices, route changes when the selected device changes, and endpoint-list notifications when
 * sound devices are added or removed.
 *
 * The ALSA "default" PCM is the route the audio engine opens when no device was selected. It is
 * chosen when it exists; otherwise the first enumerated PCM of the configured direction is used.
 * Headphone and Bluetooth heuristics read the ALSA hint description, because ALSA exposes no
 * form-factor property. Route changes are detected by watching `/dev/snd` for hardware changes and
 * by periodically re-enumerating the PCM hints, which also picks up a changed `default` PCM of
 * PipeWire/PulseAudio or the ALSA configuration. The watcher only runs while the session is active.
 *
 * Threading
 * ---------
 * The watcher thread is the only writer of the route snapshot. It reports events through the
 * callback of the common AudioSession, which forwards them to the session's listener dispatcher.
 * `currentRoute()` reads the snapshot under a mutex and is safe from any thread.
 */

#include "private/audio/AudioSessionBackend.h"

#include <alsa/asoundlib.h>
#include <minilog/log.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace coral {

namespace {

/** One ALSA PCM hint. */
struct PcmDevice {
  std::string id;
  std::string description;
};

/** The part of the ALSA hint scan the session needs. */
struct DeviceLists {
  std::vector<PcmDevice> inputs;
  std::vector<PcmDevice> outputs;
};

/** The state the watcher compares between two scans. */
struct RouteSnapshot {
  AudioRoute route;
  std::string selectedId;
  std::string deviceListKey;
  std::vector<std::string> routeDeviceIds;
};

std::string lowerCase(std::string text) {
  for (char& character: text) {
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return text;
}

bool containsAny(const std::string& text, std::initializer_list<const char*> needles) {
  for (const char* needle: needles) {
    if (text.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

std::string cleanDescription(const char* description, const std::string& fallback) {
  if (description == nullptr) {
    return fallback;
  }
  std::string result;
  result.reserve(std::strlen(description));
  bool pendingSpace = false;
  for (const char* character = description; *character != '\0'; ++character) {
    if (*character == '\n' || *character == '\r' || *character == '\t') {
      pendingSpace = !result.empty();
      continue;
    }
    if (pendingSpace && *character != ' ') {
      result.push_back(' ');
      pendingSpace = false;
    }
    result.push_back(*character);
  }
  while (!result.empty() && result.back() == ' ') {
    result.pop_back();
  }
  return result.empty() ? fallback : result;
}

std::vector<PcmDevice> enumeratePcmDevices(const bool input) {
  std::vector<PcmDevice> devices;
  void** hints = nullptr;
  if (snd_device_name_hint(-1, "pcm", &hints) < 0) {
    return devices;
  }
  for (void** hint = hints; hint != nullptr && *hint != nullptr; ++hint) {
    char* name = snd_device_name_get_hint(*hint, "NAME");
    char* description = snd_device_name_get_hint(*hint, "DESC");
    char* direction = snd_device_name_get_hint(*hint, "IOID");
    const std::string id = name != nullptr ? name : "";
    const std::string ioid = direction != nullptr ? direction : "";
    const std::string descriptionText = cleanDescription(description, id);
    std::free(name);
    std::free(description);
    std::free(direction);
    if (id.empty()) {
      continue;
    }
    // An unset IOID means the PCM is usable in both directions.
    if ((input && ioid == "Output") || (!input && ioid == "Input")) {
      continue;
    }
    PcmDevice device;
    device.id = id;
    device.description = descriptionText;
    devices.push_back(std::move(device));
  }
  snd_device_name_free_hint(hints);
  return devices;
}

DeviceLists enumerateDevices() {
  DeviceLists devices;
  devices.inputs = enumeratePcmDevices(true);
  devices.outputs = enumeratePcmDevices(false);
  return devices;
}

std::string listKey(const DeviceLists& devices) {
  std::vector<std::string> entries;
  entries.reserve(devices.inputs.size() + devices.outputs.size());
  for (const auto& device: devices.inputs) {
    entries.push_back("i:" + device.id);
  }
  for (const auto& device: devices.outputs) {
    entries.push_back("o:" + device.id);
  }
  std::sort(entries.begin(), entries.end());
  entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
  std::string key;
  for (const auto& entry: entries) {
    key.append(entry);
    key.push_back('\n');
  }
  return key;
}

const PcmDevice* selectDevice(const std::vector<PcmDevice>& devices) {
  if (devices.empty()) {
    return nullptr;
  }
  const auto findById = [&devices](const char* id) -> const PcmDevice* {
    for (const auto& device: devices) {
      if (device.id == id) {
        return &device;
      }
    }
    return nullptr;
  };
  if (const auto* device = findById("default")) {
    return device;
  }
  if (const auto* device = findById("sysdefault")) {
    return device;
  }
  return &devices.front();
}

AudioRoute routeForDevice(const PcmDevice& device) {
  AudioRoute route;
  route.name = device.description.empty() ? device.id : device.description;
  const std::string searchable = lowerCase(device.id + " " + device.description);
  route.isHeadphones = containsAny(searchable,
    { "headphone", "headset", "earphone", "earbud" });
  route.isBluetooth = containsAny(searchable, { "bluetooth", "bluez", "a2dp", "bth" });
  return route;
}

RouteSnapshot makeSnapshot(const AudioSessionConfiguration& configuration) {
  RouteSnapshot snapshot;
  const DeviceLists devices = enumerateDevices();
  snapshot.deviceListKey = listKey(devices);
  const auto& routeDevices =
    configuration.usage == AudioUsage::Recording ? devices.inputs : devices.outputs;
  for (const auto& device: routeDevices) {
    snapshot.routeDeviceIds.push_back(device.id);
  }
  if (const auto* selected = selectDevice(routeDevices)) {
    snapshot.selectedId = selected->id;
    snapshot.route = routeForDevice(*selected);
  }
  return snapshot;
}

bool containsId(const std::vector<std::string>& ids, const std::string& id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

} // namespace anonymous

class AudioSessionLinuxBackend final : public AudioSessionBackend {
  public:
  AudioSessionLinuxBackend() : mWakeFd(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {
  }

  ~AudioSessionLinuxBackend() override {
    stopWatcher();
    if (mWakeFd >= 0) {
      ::close(mWakeFd);
      mWakeFd = -1;
    }
  }

  AudioSessionLinuxBackend(const AudioSessionLinuxBackend&) = delete;
  AudioSessionLinuxBackend& operator=(const AudioSessionLinuxBackend&) = delete;

  bool configure(const AudioSessionConfiguration& configuration,
      std::string* /* outError */) override {
    bool active = false;
    {
      const std::lock_guard<std::mutex> guard(mStateMutex);
      mConfiguration = configuration;
      active = mActive;
    }
    if (active) {
      RouteSnapshot snapshot = makeSnapshot(configuration);
      const std::lock_guard<std::mutex> guard(mStateMutex);
      mSnapshot = std::move(snapshot);
      mRoute = mSnapshot.route;
    }
    return true;
  }

  bool activate(std::string* /* outError */) override {
    const std::lock_guard<std::mutex> lifecycle(mLifecycleMutex);
    {
      const std::lock_guard<std::mutex> guard(mStateMutex);
      if (mActive) {
        return true;
      }
      mSnapshot = makeSnapshot(mConfiguration);
      mRoute = mSnapshot.route;
      mActive = true;
    }
    startWatcher();
    return true;
  }

  void deactivate() override {
    stopWatcher();
    const std::lock_guard<std::mutex> guard(mStateMutex);
    mActive = false;
  }

  [[nodiscard]] AudioRoute currentRoute() const override {
    const std::lock_guard<std::mutex> guard(mStateMutex);
    return mRoute;
  }

  private:
  void startWatcher() {
    if (mThread.joinable()) {
      return;
    }
    mStop.store(false, std::memory_order_release);
    mThread = std::thread([this] { runWatcher(); });
  }

  void stopWatcher() {
    const std::lock_guard<std::mutex> lifecycle(mLifecycleMutex);
    if (!mThread.joinable()) {
      return;
    }
    mStop.store(true, std::memory_order_release);
    if (mWakeFd >= 0) {
      const uint64_t wake = 1;
      const ssize_t written = ::write(mWakeFd, &wake, sizeof(wake));
      static_cast<void>(written);
    }
    mThread.join();
  }

  void runWatcher() {
    int inotifyFd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    int watchId = -1;
    if (inotifyFd >= 0) {
      watchId = ::inotify_add_watch(inotifyFd, "/dev/snd",
        IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_MOVED_FROM | IN_ATTRIB);
    }

    while (!mStop.load(std::memory_order_acquire)) {
      pollfd descriptors[2] = {};
      nfds_t count = 0;
      if (inotifyFd >= 0) {
        descriptors[count].fd = inotifyFd;
        descriptors[count].events = POLLIN;
        ++count;
      }
      if (mWakeFd >= 0) {
        descriptors[count].fd = mWakeFd;
        descriptors[count].events = POLLIN;
        ++count;
      }
      const int ready = count > 0
        ? ::poll(descriptors, count, 1000)
        : ::poll(nullptr, 0, 1000);
      if (ready < 0 && errno == EINTR) {
        continue;
      }
      if (inotifyFd >= 0 && (descriptors[0].revents & POLLIN) != 0) {
        alignas(inotify_event) char buffer[4096];
        while (::read(inotifyFd, buffer, sizeof(buffer)) > 0) {
        }
      }
      if (mWakeFd >= 0 && count > (inotifyFd >= 0 ? 1u : 0u)) {
        const pollfd& wake = descriptors[count - 1];
        if (wake.fd == mWakeFd && (wake.revents & POLLIN) != 0) {
          uint64_t value = 0;
          const ssize_t readResult = ::read(mWakeFd, &value, sizeof(value));
          static_cast<void>(readResult);
        }
      }
      if (mStop.load(std::memory_order_acquire)) {
        break;
      }
      evaluate();
    }

    if (inotifyFd >= 0) {
      if (watchId >= 0) {
        ::inotify_rm_watch(inotifyFd, watchId);
      }
      ::close(inotifyFd);
    }
  }

  void evaluate() {
    AudioSessionConfiguration configuration;
    RouteSnapshot previous;
    {
      const std::lock_guard<std::mutex> guard(mStateMutex);
      configuration = mConfiguration;
      previous = mSnapshot;
    }
    RouteSnapshot next = makeSnapshot(configuration);
    const bool deviceListChanged = next.deviceListKey != previous.deviceListKey;
    const bool routeChanged =
      next.route != previous.route || next.selectedId != previous.selectedId;
    if (!deviceListChanged && !routeChanged) {
      return;
    }
    {
      const std::lock_guard<std::mutex> guard(mStateMutex);
      mSnapshot = next;
      mRoute = next.route;
    }
    if (deviceListChanged) {
      AudioSessionBackendEvent event;
      event.type = AudioSessionBackendEventType::AudioDeviceListChanged;
      emitEvent(std::move(event));
    }
    if (!routeChanged) {
      return;
    }

    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::RouteChanged;
    event.previousRoute = previous.route;
    event.currentRoute = next.route;
    const bool previousSelectedSurvived = containsId(next.routeDeviceIds, previous.selectedId);
    if (!previous.selectedId.empty() && !previousSelectedSurvived) {
      event.routeChangeReason = AudioRouteChangeReason::OldDeviceUnavailable;
    } else if (previous.selectedId.empty() && !next.selectedId.empty()) {
      event.routeChangeReason = AudioRouteChangeReason::NewDeviceAvailable;
    } else if (previous.selectedId != next.selectedId) {
      event.routeChangeReason = AudioRouteChangeReason::DefaultDeviceChanged;
    } else if (previous.route.name.empty() && !next.route.name.empty()) {
      event.routeChangeReason = AudioRouteChangeReason::NewDeviceAvailable;
    } else if (!previous.route.name.empty() && next.route.name.empty()) {
      event.routeChangeReason = AudioRouteChangeReason::OldDeviceUnavailable;
    } else {
      event.routeChangeReason = AudioRouteChangeReason::Unknown;
    }
    MINILOG_DEBUG("AudioSession(Linux): route changed from '{}' to '{}' (reason {})",
      previous.route.name, next.route.name, static_cast<int32_t>(event.routeChangeReason));
    emitEvent(std::move(event));
  }

  mutable std::mutex mStateMutex;
  std::mutex mLifecycleMutex;
  AudioSessionConfiguration mConfiguration;
  RouteSnapshot mSnapshot;
  AudioRoute mRoute;
  bool mActive = false;
  std::atomic<bool> mStop{ false };
  int mWakeFd = -1;
  std::thread mThread;
};

std::unique_ptr<AudioSessionBackend> CreateAudioSessionBackend() {
  return std::make_unique<AudioSessionLinuxBackend>();
}

} // namespace coral
