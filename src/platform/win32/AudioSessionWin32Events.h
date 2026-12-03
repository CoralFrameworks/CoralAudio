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

#ifndef CORAL_AUDIO_WIN32_AUDIO_SESSION_EVENTS_H
#define CORAL_AUDIO_WIN32_AUDIO_SESSION_EVENTS_H

// The Windows headers have to be pulled in first and with these switches, so the file can be
// included from the backend and from the Windows-only test without depending on the includer.
#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <audiopolicy.h>

#include "private/audio/AudioSessionBackend.h"

namespace coral {
namespace win32 {

/**
 * Maps a WASAPI session-disconnect reason to the platform-independent session event.
 *
 * Every disconnect reason invalidates the streams that belong to the session, so the common
 * layer reports a disconnect and leaves rebuilding to the application. A server shutdown is the
 * Windows form of a media-services reset: the audio service went away and every audio object has
 * to be rebuilt.
 *
 * This is a free function on purpose: the mapping is the part of the backend that can be tested
 * without an audio endpoint, so the Windows test calls it directly.
 */
inline AudioSessionBackendEvent mapSessionDisconnectReason(const AudioSessionDisconnectReason reason) {
  AudioSessionBackendEvent event;
  switch (reason) {
    case DisconnectReasonServerShutdown:
      event.type = AudioSessionBackendEventType::MediaServicesReset;
      break;

    case DisconnectReasonDeviceRemoval:
    case DisconnectReasonFormatChanged:
    case DisconnectReasonSessionLogoff:
    case DisconnectReasonSessionDisconnected:
    case DisconnectReasonExclusiveModeOverride:
    default:
      event.type = AudioSessionBackendEventType::SessionDisconnected;
      break;
  }
  return event;
}

/**
 * Builds the event a communication duck/unduck notification turns into.
 *
 * The ducking pair is the Windows counterpart of an Android `AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK`
 * and its focus gain: the application keeps playing while it attenuates, and restores the
 * playback when the communication stream closes.
 */
inline AudioSessionBackendEvent makeDuckingEvent(const bool ducking) {
  AudioSessionBackendEvent event;
  if (ducking) {
    event.type = AudioSessionBackendEventType::InterruptionBegan;
    event.interruptionType = AudioInterruptionType::TransientCanDuck;
  } else {
    event.type = AudioSessionBackendEventType::InterruptionEnded;
    event.shouldResume = true;
  }
  return event;
}

} // namespace win32
} // namespace coral

#endif // CORAL_AUDIO_WIN32_AUDIO_SESSION_EVENTS_H
