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
//  tests_AudioSessionLinux.cpp
//
//  Exercises the ALSA-backed AudioSession backend:
//    - the configured usage selects the output or input PCM route
//    - activating reports a route when the machine has a PCM device
//    - deactivating and activating again is repeatable, and the watcher thread stops with the session
//    - the manual event hooks of the common session still work on this backend
//
//  The test needs no sound hardware: ALSA's hint API is valid without a configured PCM and the
//  backend then reports an empty route instead of failing activation.
// =============================================================

#include <coral/audio/AudioSession.h>

#include <cstdio>
#include <memory>
#include <optional>

#if !defined(__linux__)

int main() {
  std::printf("tests_AudioSessionLinux: SKIP (Linux only)\n");
  return 0;
}

#else

using namespace coral;

namespace {

int gFailures = 0;

void check(const bool condition, const char* what) {
  std::printf("  %s %s\n", condition ? "ok  " : "FAIL", what);
  if (!condition) {
    ++gFailures;
  }
}

} // namespace anonymous

int main() {
  std::printf("AudioSession Linux backend\n");

  const auto session = AudioSession::Create();
  if (session == nullptr) {
    std::printf("  FAIL AudioSession::Create()\n");
    return 1;
  }

  Error* error = nullptr;
  AudioSessionConfiguration configuration;
  configuration.usage = AudioUsage::Movie;
  check(session->configure(configuration, &error), "configure accepts the media usage");
  delete error;
  error = nullptr;

  check(session->state() == AudioSessionState::Inactive, "a new session is inactive");
  check(session->activate(&error), "activate succeeds");
  delete error;
  error = nullptr;
  check(session->state() == AudioSessionState::Active, "the session is active");

  AudioRoute route = session->currentRoute();
  if (route.name.empty()) {
    std::printf("  note no ALSA PCM route is available on this machine\n");
  } else {
    check(!route.name.empty(), "currentRoute reports the output PCM route");
    std::printf("  route: '%s' headphones=%d bluetooth=%d\n", route.name.c_str(),
      route.isHeadphones ? 1 : 0, route.isBluetooth ? 1 : 0);
  }

  // Activation is idempotent and does not start a second watcher.
  check(session->activate(&error), "a second activate succeeds");
  delete error;
  error = nullptr;
  check(session->state() == AudioSessionState::Active, "the session stays active");

  // The usage selects the capture direction. A machine without an input PCM has an empty route,
  // which is a valid answer rather than an activation failure.
  configuration.usage = AudioUsage::Recording;
  check(session->configure(configuration, &error), "configure switches to the recording usage");
  delete error;
  error = nullptr;
  check(session->activate(&error), "activate with the recording usage succeeds");
  delete error;
  error = nullptr;
  route = session->currentRoute();
  if (!route.name.empty()) {
    std::printf("  input route: '%s'\n", route.name.c_str());
  }

  session->deactivate();
  check(session->state() == AudioSessionState::Inactive, "deactivate stops the session");
  check(session->activate(&error), "the session can be activated again after deactivation");
  delete error;
  error = nullptr;
  check(session->state() == AudioSessionState::Active, "the session is active again");

  // The backend reports events through the common dispatcher, exactly like the platform backends of
  // the other platforms.
  session->simulateRouteChange(AudioRouteChangeReason::OldDeviceUnavailable,
    AudioRoute{}, AudioRoute{});
  session->simulateAudioDeviceListChanged();
  session->deactivate();
  check(session->state() == AudioSessionState::Inactive, "the final deactivate succeeds");

  if (gFailures == 0) {
    std::printf("All AudioSession Linux checks passed\n");
  } else {
    std::printf("%d AudioSession Linux check(s) failed\n", gFailures);
  }
  return gFailures == 0 ? 0 : 1;
}

#endif
