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

#include "platform/ios/AudioStreamIOS.h"

#include "private/audio/AudioStreamBuilder.h"

#include <minilog/log.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <system_error>
#include <thread>

namespace coral {

namespace {

constexpr uint32_t kDefaultFramesPerBurst = 1024;
constexpr uint32_t kDefaultCapacityFrames = 4096;

AudioStreamBasicDescription interleavedFloatDescription(const double sampleRate, const uint32_t channels) {
  AudioStreamBasicDescription description{};
  description.mSampleRate = sampleRate;
  description.mFormatID = kAudioFormatLinearPCM;
  description.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
  description.mBytesPerPacket = static_cast<UInt32>(sizeof(float) * channels);
  description.mFramesPerPacket = 1;
  description.mBytesPerFrame = static_cast<UInt32>(sizeof(float) * channels);
  description.mChannelsPerFrame = channels;
  description.mBitsPerChannel = 32;
  return description;
}

} // namespace anonymous

/**
 * The one RemoteIO unit of the process.
 *
 * One RemoteIO unit has an output element 0 and an input element 1, and both can be enabled at the
 * same time. Sharing it means the engine's input and output nodes do not compete for the audio
 * engine and the route: the unit is created by the first stream, the second stream attaches its
 * direction, and the unit starts on the first `start()` and stops on the last `stop()`.
 *
 * The unit is initialized lazily, when the first attached stream starts. If a second direction
 * attaches before that point, the enable flags and both callbacks are reconfigured first. Adding a
 * direction to a running unit is rejected: the engine prepares both nodes before it starts.
 */
class RemoteIOUnitHost final {
  public:
  static RemoteIOUnitHost& instance() {
    static RemoteIOUnitHost host;
    return host;
  }

  ~RemoteIOUnitHost() { disposeUnit(); }

  Result attach(AudioStreamIOS* stream) {
    if (stream == nullptr) {
      return Result::ErrorNull;
    }

    const std::lock_guard<std::mutex> guard(mLock);
    if (mRender == stream || mCapture == stream) {
      return Result::OK;
    }
    if (mRender != nullptr && mCapture != nullptr) {
      return Result::ErrorUnavailable;
    }
    if (mStartCount > 0) {
      return Result::ErrorInvalidState;
    }
    if (mInitialized) {
      AudioUnitUninitialize(mUnit);
      mInitialized = false;
    }

    if (mUnit == nullptr) {
      const Result created = createUnitLocked();
      if (created != Result::OK) {
        return created;
      }
    }

    if (stream->isRender()) {
      mRender = stream;
    } else {
      mCapture = stream;
    }

    const Result configured = configureLocked();
    if (configured != Result::OK) {
      if (mRender == stream) {
        mRender = nullptr;
      }
      if (mCapture == stream) {
        mCapture = nullptr;
      }
      return configured;
    }
    return Result::OK;
  }

  void detach(AudioStreamIOS* stream) {
    const std::lock_guard<std::mutex> guard(mLock);
    if (stream == nullptr) {
      return;
    }

    if (stream->mRunning.exchange(false, std::memory_order_acq_rel)) {
      stream->setDataCallbackEnabled(false);
      decrementAndStopLocked();
    }

    if (mRender == stream) {
      mRender = nullptr;
    }
    if (mCapture == stream) {
      mCapture = nullptr;
    }

    if (mRender == nullptr && mCapture == nullptr) {
      disposeUnit();
      return;
    }

    if (mInitialized && mStartCount == 0) {
      AudioUnitUninitialize(mUnit);
      mInitialized = false;
      (void) configureLocked();
    }
  }

  Result start(AudioStreamIOS* stream) {
    const std::lock_guard<std::mutex> guard(mLock);
    if (stream == nullptr || (mRender != stream && mCapture != stream)) {
      return Result::ErrorInvalidState;
    }

    if (mStartCount == 0) {
      if (!mInitialized) {
        const OSStatus status = AudioUnitInitialize(mUnit);
        if (status != noErr) {
          return AudioStreamIOS::resultFromOSStatus(status, "AudioUnitInitialize");
        }
        mInitialized = true;
      }
      stream->setDataCallbackEnabled(true);
      stream->mRunning.store(true, std::memory_order_release);
      const OSStatus status = AudioOutputUnitStart(mUnit);
      if (status != noErr) {
        stream->mRunning.store(false, std::memory_order_release);
        stream->setDataCallbackEnabled(false);
        return AudioStreamIOS::resultFromOSStatus(status, "AudioOutputUnitStart");
      }
    } else {
      stream->setDataCallbackEnabled(true);
      stream->mRunning.store(true, std::memory_order_release);
    }
    mStartCount++;
    return Result::OK;
  }

  void stop(AudioStreamIOS* stream) {
    const std::lock_guard<std::mutex> guard(mLock);
    if (stream == nullptr || !stream->mRunning.exchange(false, std::memory_order_acq_rel)) {
      return;
    }
    stream->setDataCallbackEnabled(false);
    decrementAndStopLocked();
  }

  void flush() {
    const std::lock_guard<std::mutex> guard(mLock);
    if (mUnit != nullptr) {
      AudioUnitReset(mUnit, kAudioUnitScope_Global, 0);
    }
  }

  [[nodiscard]] AudioUnit unit() const { return mUnit; }

  private:
  RemoteIOUnitHost() = default;

  Result createUnitLocked() {
    AudioComponentDescription description{};
    description.componentType = kAudioUnitType_Output;
    description.componentSubType = kAudioUnitSubType_RemoteIO;
    description.componentManufacturer = kAudioUnitManufacturer_Apple;

    AudioComponent component = AudioComponentFindNext(nullptr, &description);
    if (component == nullptr) {
      MINILOG_ERROR("RemoteIO audio component was not found");
      return Result::ErrorUnavailable;
    }
    const OSStatus status = AudioComponentInstanceNew(component, &mUnit);
    if (status != noErr || mUnit == nullptr) {
      mUnit = nullptr;
      return AudioStreamIOS::resultFromOSStatus(status, "AudioComponentInstanceNew");
    }
    return Result::OK;
  }

  Result configureLocked() {
    if (mUnit == nullptr) {
      return Result::ErrorInvalidState;
    }

    UInt32 outputEnabled = mRender != nullptr ? 1 : 0;
    OSStatus status = AudioUnitSetProperty(mUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0,
            &outputEnabled, sizeof(outputEnabled));
    if (status != noErr) {
      return AudioStreamIOS::resultFromOSStatus(status, "EnableIO(output)");
    }

    UInt32 inputEnabled = mCapture != nullptr ? 1 : 0;
    status = AudioUnitSetProperty(mUnit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &inputEnabled,
            sizeof(inputEnabled));
    if (status != noErr) {
      return AudioStreamIOS::resultFromOSStatus(status, "EnableIO(input)");
    }

    if (mRender != nullptr) {
      const Result format = mRender->applyFormat(mUnit);
      if (format != Result::OK) {
        return format;
      }
    }
    if (mCapture != nullptr) {
      const Result format = mCapture->applyFormat(mUnit);
      if (format != Result::OK) {
        return format;
      }
    }

    status = AudioUnitSetProperty(mUnit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0,
            &mRenderCallback, sizeof(mRenderCallback));
    if (status != noErr) {
      return AudioStreamIOS::resultFromOSStatus(status, "SetRenderCallback");
    }
    status = AudioUnitSetProperty(mUnit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0,
            &mInputCallback, sizeof(mInputCallback));
    if (status != noErr) {
      return AudioStreamIOS::resultFromOSStatus(status, "SetInputCallback");
    }
    return Result::OK;
  }

  void decrementAndStopLocked() {
    if (mStartCount > 0) {
      mStartCount--;
      if (mStartCount == 0 && mUnit != nullptr) {
        AudioOutputUnitStop(mUnit);
      }
    }
  }

  void disposeUnit() {
    if (mUnit != nullptr) {
      AudioOutputUnitStop(mUnit);
      AudioUnitUninitialize(mUnit);
      AudioComponentInstanceDispose(mUnit);
      mUnit = nullptr;
    }
    mInitialized = false;
    mStartCount = 0;
  }

  static OSStatus renderCallbackEntry(void* refCon, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* timestamp,
          UInt32 /* busNumber */, UInt32 numFrames, ::AudioBufferList* ioData) {
    return static_cast<RemoteIOUnitHost*>(refCon)->dispatchRender(flags, timestamp, numFrames, ioData);
  }

  static OSStatus inputCallbackEntry(void* refCon, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* timestamp,
          UInt32 /* busNumber */, UInt32 numFrames, ::AudioBufferList* /* ioData */) {
    return static_cast<RemoteIOUnitHost*>(refCon)->dispatchInput(flags, timestamp, numFrames);
  }

  OSStatus dispatchRender(AudioUnitRenderActionFlags* flags, const AudioTimeStamp* timestamp, const UInt32 numFrames,
          ::AudioBufferList* ioData) {
    AudioStreamIOS* stream = nullptr;
    {
      const std::lock_guard<std::mutex> guard(mLock);
      stream = mRender;
    }
    if (stream == nullptr) {
      for (UInt32 index = 0; ioData != nullptr && index < ioData->mNumberBuffers; ++index) {
        std::memset(ioData->mBuffers[index].mData, 0, ioData->mBuffers[index].mDataByteSize);
      }
      return noErr;
    }
    return stream->onRender(flags, timestamp, numFrames, ioData);
  }

  OSStatus dispatchInput(AudioUnitRenderActionFlags* flags, const AudioTimeStamp* timestamp, const UInt32 numFrames) {
    AudioStreamIOS* stream = nullptr;
    {
      const std::lock_guard<std::mutex> guard(mLock);
      stream = mCapture;
    }
    return stream != nullptr ? stream->onInput(flags, timestamp, numFrames) : noErr;
  }

  AudioUnit mUnit = nullptr;
  bool mInitialized = false;
  uint32_t mStartCount = 0;
  AudioStreamIOS* mRender = nullptr;
  AudioStreamIOS* mCapture = nullptr;
  std::mutex mLock;

  AURenderCallbackStruct mRenderCallback{ renderCallbackEntry, this };
  AURenderCallbackStruct mInputCallback{ inputCallbackEntry, this };
};

AudioStreamIOS::AudioStreamIOS(const AudioStreamBuilder& builder) noexcept
        : AudioStream(builder),
          mHost(&RemoteIOUnitHost::instance()) {}

AudioStreamIOS::~AudioStreamIOS() {
  if (mHost != nullptr) {
    mHost->detach(this);
  }
}

std::shared_ptr<AudioStream> AudioStreamIOS::Create(const AudioStreamBuilder& builder) {
  return std::make_shared<AudioStreamIOS>(builder);
}

Result AudioStreamIOS::open() {
  if (mHost == nullptr) {
    return Result::ErrorInvalidState;
  }
  if (!isDataCallbackSpecified()) {
    MINILOG_ERROR("AudioStreamIOS supports callback mode only");
    return Result::ErrorUnimplemented;
  }
  const Result attached = mHost->attach(this);
  if (attached != Result::OK) {
    return attached;
  }
  mFatalErrorReported.store(false, std::memory_order_release);
  mErrorCallbackResult = Result::OK;
  setState(StreamState::Open);
  return Result::OK;
}

Result AudioStreamIOS::release() {
  if (mHost != nullptr) {
    mHost->detach(this);
  }
  setState(StreamState::Uninitialized);
  return Result::OK;
}

Result AudioStreamIOS::close() {
  if (mHost != nullptr) {
    mHost->detach(this);
  }
  setState(StreamState::Closed);
  return Result::OK;
}

Result AudioStreamIOS::requestStart() {
  if (mHost == nullptr) {
    return Result::ErrorInvalidState;
  }
  if (mState.load(std::memory_order_acquire) == StreamState::Started) {
    return Result::OK;
  }
  setState(StreamState::Starting);
  const Result result = mHost->start(this);
  if (result != Result::OK) {
    setState(StreamState::Stopped);
    return result;
  }
  setState(StreamState::Started);
  return Result::OK;
}

Result AudioStreamIOS::requestPause() {
  if (mHost == nullptr) {
    return Result::ErrorInvalidState;
  }
  if (mState.load(std::memory_order_acquire) == StreamState::Paused) {
    return Result::OK;
  }
  setState(StreamState::Pausing);
  mHost->stop(this);
  setState(StreamState::Paused);
  return Result::OK;
}

Result AudioStreamIOS::requestFlush() {
  if (mHost == nullptr) {
    return Result::ErrorInvalidState;
  }
  setState(StreamState::Flushing);
  mHost->flush();
  setState(StreamState::Flushed);
  return Result::OK;
}

Result AudioStreamIOS::requestStop() {
  if (mHost == nullptr) {
    return Result::ErrorInvalidState;
  }
  if (mState.load(std::memory_order_acquire) == StreamState::Stopped) {
    return Result::OK;
  }
  setState(StreamState::Stopping);
  mHost->stop(this);
  setState(StreamState::Stopped);
  return Result::OK;
}

StreamState AudioStreamIOS::getState() { return mState.load(std::memory_order_acquire); }

Result AudioStreamIOS::waitForStateChange(StreamState inputState, StreamState* nextState,
        const int64_t timeoutNanoseconds) {
  std::unique_lock<std::mutex> lock(mLock);
  const auto timeout = std::chrono::nanoseconds(std::max<int64_t>(timeoutNanoseconds, 0));
  const bool changed = mStateChanged.wait_for(lock, timeout,
          [this, inputState] { return mState.load(std::memory_order_acquire) != inputState; });
  if (nextState != nullptr) {
    *nextState = mState.load(std::memory_order_acquire);
  }
  return changed ? Result::OK : Result::ErrorTimeout;
}

bool AudioStreamIOS::isXRunCountSupported() const { return false; }

void* AudioStreamIOS::getUnderlyingStream() const { return mHost != nullptr ? mHost->unit() : nullptr; }

// ==================================================================================================
// Format and callbacks
// ==================================================================================================

Result AudioStreamIOS::applyFormat(AudioUnit unit) {
  // The unit knows the route's hardware format after EnableIO. Use it for the client format so
  // RemoteIO does not have to provide a rate the route cannot; the graph's converters adapt to
  // whatever getSampleRate()/getChannelCount() report after open().
  AudioStreamBasicDescription hardware{};
  UInt32 size = sizeof(hardware);
  const AudioUnitScope deviceScope = isRender() ? kAudioUnitScope_Output : kAudioUnitScope_Input;
  const AudioUnitElement deviceElement = isRender() ? 0 : 1;
  const OSStatus queryStatus =
          AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat, deviceScope, deviceElement, &hardware, &size);
  if (queryStatus != noErr) {
    MINILOG_WARN("RemoteIO could not query the route format: {}", static_cast<int>(queryStatus));
    hardware = {};
  }

  double sampleRate = hardware.mSampleRate > 0 ? hardware.mSampleRate : static_cast<double>(getSampleRate());
  if (sampleRate <= 0) {
    sampleRate = 48000.0;
  }
  uint32_t channels = hardware.mChannelsPerFrame > 0 ? hardware.mChannelsPerFrame : getChannelCount();
  if (channels == 0) {
    channels = 2;
  }

  const AudioStreamBasicDescription description = interleavedFloatDescription(sampleRate, channels);
  const AudioUnitScope clientScope = isRender() ? kAudioUnitScope_Input : kAudioUnitScope_Output;
  const AudioUnitElement clientElement = isRender() ? 0 : 1;
  const OSStatus status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, clientScope, clientElement,
          &description, sizeof(description));
  if (status != noErr) {
    return resultFromOSStatus(status, "SetRemoteIOStreamFormat");
  }

  AudioStreamBasicDescription accepted{};
  size = sizeof(accepted);
  const OSStatus readBack =
          AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat, clientScope, clientElement, &accepted, &size);
  if (readBack == noErr && accepted.mSampleRate > 0 && accepted.mChannelsPerFrame > 0) {
    mSampleRate = static_cast<uint64_t>(accepted.mSampleRate);
    mChannelCount = accepted.mChannelsPerFrame;
  } else {
    mSampleRate = static_cast<uint64_t>(sampleRate);
    mChannelCount = channels;
  }
  mFormat = AudioSampleFormat::kFloat;

  UInt32 maxFrames = 0;
  size = sizeof(maxFrames);
  AudioUnitGetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, &size);
  mFramesPerBurst = maxFrames > 0 ? maxFrames : kDefaultFramesPerBurst;
  const uint32_t requestedCapacity = getBufferCapacityInFrames();
  mBufferCapacityInFrames =
          (requestedCapacity == 0 || requestedCapacity == kUnspecified) ? kDefaultCapacityFrames : requestedCapacity;
  mBufferCapacityInFrames = std::max(mBufferCapacityInFrames, mFramesPerBurst);

  if (!isRender()) {
    const auto capacityBytes = static_cast<size_t>(mBufferCapacityInFrames) * bytesPerFrame();
    mCaptureBuffer.assign(capacityBytes, 0);
    mCaptureBufferList.mNumberBuffers = 1;
    mCaptureBufferList.mBuffers[0].mNumberChannels = mChannelCount;
    mCaptureBufferList.mBuffers[0].mDataByteSize = static_cast<UInt32>(capacityBytes);
    mCaptureBufferList.mBuffers[0].mData = mCaptureBuffer.data();
  }

  calculateDefaultDelayBeforeCloseMillis();
  return Result::OK;
}

OSStatus AudioStreamIOS::onRender(AudioUnitRenderActionFlags* /* flags */, const AudioTimeStamp* /* timestamp */,
        const UInt32 numFrames, ::AudioBufferList* ioData) {
  if (ioData == nullptr || ioData->mNumberBuffers == 0) {
    return noErr;
  }
  if (!mRunning.load(std::memory_order_acquire) || !isDataCallbackEnabled()) {
    for (UInt32 index = 0; index < ioData->mNumberBuffers; ++index) {
      std::memset(ioData->mBuffers[index].mData, 0, ioData->mBuffers[index].mDataByteSize);
    }
    return noErr;
  }
  void* data = ioData->mBuffers[0].mData;
  if (data == nullptr) {
    return noErr;
  }
  (void) fireDataCallback(data, numFrames);
  mFramesWritten.fetch_add(numFrames, std::memory_order_relaxed);
  return noErr;
}

OSStatus AudioStreamIOS::onInput(AudioUnitRenderActionFlags* flags, const AudioTimeStamp* timestamp,
        const UInt32 numFrames) {
  const AudioUnit unit = mHost != nullptr ? mHost->unit() : nullptr;
  if (!mRunning.load(std::memory_order_acquire) || unit == nullptr || !isDataCallbackEnabled()) {
    return noErr;
  }

  const size_t requiredBytes = static_cast<size_t>(numFrames) * bytesPerFrame();
  if (mCaptureBuffer.size() < requiredBytes) {
    mCaptureBuffer.resize(requiredBytes);
    mCaptureBufferList.mBuffers[0].mData = mCaptureBuffer.data();
  }
  mCaptureBufferList.mBuffers[0].mDataByteSize = static_cast<UInt32>(requiredBytes);

  const OSStatus status = AudioUnitRender(unit, flags, timestamp, 1, numFrames, &mCaptureBufferList);
  if (status != noErr) {
    reportError(resultFromOSStatus(status, "AudioUnitRender"), "AudioUnitRender");
    return status;
  }

  (void) fireDataCallback(mCaptureBufferList.mBuffers[0].mData, numFrames);
  mFramesRead.fetch_add(numFrames, std::memory_order_relaxed);
  return noErr;
}

// ==================================================================================================
// Helpers
// ==================================================================================================

void AudioStreamIOS::setState(const StreamState state) {
  mState.store(state, std::memory_order_release);
  mStateChanged.notify_all();
}

void AudioStreamIOS::reportError(const Result error, const char* operation) {
  if (mFatalErrorReported.exchange(true)) {
    return;
  }
  mErrorCallbackResult = error;
  MINILOG_ERROR("RemoteIO stream failed in {}: {}", operation, convertToText(error));
  setState(StreamState::Disconnected);

  const auto callback = getErrorCallback();
  if (callback == nullptr) {
    return;
  }

  // The documented reaction to an audio-unit error is to stop and close the stream, which must not
  // run on the IO thread. The engine's error callback receives the notification on a helper thread.
  auto shared = lockWeakThis();
  if (!shared) {
    return;
  }
  try {
    std::thread([shared, error] {
      auto* stream = shared.get();
      const auto errorCallback = stream->getErrorCallback();
      if (errorCallback == nullptr) {
        return;
      }
      if (errorCallback->onError(stream, error)) {
        return;
      }
      errorCallback->onErrorBeforeClose(stream, error);
      stream->close();
      errorCallback->onErrorAfterClose(stream, error);
    }).detach();
  } catch (const std::system_error& exception) {
    MINILOG_ERROR("Could not start the RemoteIO error thread: {}", exception.what());
  }
}

Result AudioStreamIOS::resultFromOSStatus(const OSStatus status, const char* operation) {
  if (status == noErr) {
    return Result::OK;
  }
  MINILOG_ERROR("RemoteIO {} failed: {}", operation, static_cast<int>(status));
  switch (status) {
    case kAudioUnitErr_InvalidProperty:
    case kAudioUnitErr_InvalidParameter:
      return Result::ErrorIllegalArgument;
    case kAudioUnitErr_Uninitialized:
    case kAudioUnitErr_InvalidElement:
      return Result::ErrorInvalidState;
    case kAudioUnitErr_CannotDoInCurrentContext:
      return Result::ErrorWouldBlock;
    case kAudioUnitErr_TooManyFramesToProcess:
      return Result::ErrorOutOfRange;
    default:
      return Result::ErrorInternal;
  }
}

} // namespace coral
