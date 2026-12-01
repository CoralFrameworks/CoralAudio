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

#ifndef CORAL_AUDIO_IOS_AUDIO_STREAM_IOS_H
#define CORAL_AUDIO_IOS_AUDIO_STREAM_IOS_H

#include "private/audio/AudioStream.h"

#include <AudioToolbox/AudioToolbox.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace coral {

class RemoteIOUnitHost;

/**
 * An `AudioStream` implemented with iOS's RemoteIO audio unit.
 *
 * RemoteIO is the iOS counterpart of the macOS AUHAL unit: it is an `AudioUnit` already wired to
 * the active `AVAudioSession` route. A single RemoteIO unit can carry both directions, so all iOS
 * streams share one process-wide `RemoteIOUnitHost`: element 0 is the render side and element 1 is
 * the capture side. The host owns the unit and starts it when the first stream starts; the streams
 * only own their format and their callback.
 *
 * The client format is interleaved float32. The sample rate and channel count are those the unit
 * reports for the session route; if the graph asked for another rate, the graph's converters adapt
 * to what `getSampleRate()`/`getChannelCount()` report after `open()`.
 *
 * `AVAudioSession` category/activation and the interruption/route policy belong to `AudioSession`;
 * this class only owns the audio unit.
 */
class AudioStreamIOS final : public AudioStream {
  public:
  static std::shared_ptr<AudioStream> Create(const AudioStreamBuilder& builder);

  explicit AudioStreamIOS(const AudioStreamBuilder& builder) noexcept;

  ~AudioStreamIOS() override;

  AudioStreamIOS(const AudioStreamIOS&) = delete;
  AudioStreamIOS& operator=(const AudioStreamIOS&) = delete;

  Result open() override;
  Result release() override;
  Result close() override;

  Result requestStart() override;
  Result requestPause() override;
  Result requestFlush() override;
  Result requestStop() override;

  StreamState getState() override;
  Result waitForStateChange(StreamState inputState, StreamState* nextState, int64_t timeoutNanoseconds) override;

  [[nodiscard]] bool isXRunCountSupported() const override;

  [[nodiscard]] void* getUnderlyingStream() const override;

  protected:
  void updateFramesWritten() override {}

  void updateFramesRead() override {}

  private:
  friend class RemoteIOUnitHost;

  OSStatus onRender(AudioUnitRenderActionFlags* flags, const AudioTimeStamp* timestamp, UInt32 numFrames,
          ::AudioBufferList* ioData);

  OSStatus onInput(AudioUnitRenderActionFlags* flags, const AudioTimeStamp* timestamp, UInt32 numFrames);

  /** Configures this stream's client format on the shared unit. */
  Result applyFormat(AudioUnit unit);

  void setState(StreamState state);
  void reportError(Result error, const char* operation);

  [[nodiscard]] bool isRender() const { return getDirection() == Direction::Render; }

  [[nodiscard]] uint32_t bytesPerFrame() const { return getChannelCount() * static_cast<uint32_t>(sizeof(float)); }

  static Result resultFromOSStatus(OSStatus status, const char* operation);

  RemoteIOUnitHost* mHost = nullptr;

  /** One callback's worth of capture data, already in the client format. */
  std::vector<uint8_t> mCaptureBuffer;
  ::AudioBufferList mCaptureBufferList{};

  std::mutex mLock;
  std::condition_variable mStateChanged;
  std::atomic<StreamState> mState{ StreamState::Uninitialized };
  std::atomic<bool> mRunning{ false };
  std::atomic<bool> mFatalErrorReported{ false };
};

} // namespace coral

#endif // CORAL_AUDIO_IOS_AUDIO_STREAM_IOS_H
