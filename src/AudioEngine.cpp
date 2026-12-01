/*
 * Copyright (C) 2023 The Coral Project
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

#include <coral/audio/AudioEngine.h>

#include "private/graph/AudioEngineImpl.h"

#include <minilog/log.h>

#include <algorithm>
#include <ranges>
#include <sstream>

namespace coral {

std::shared_ptr<AudioEngine> AudioEngine::Create() {
  auto engine = std::make_shared<AudioEngineImpl>();
  engine->init();
  return engine;
}

void AudioEngine::Destroy(std::shared_ptr<AudioEngine> engine) {
  if (engine) {
    engine->shutdown();
    engine.reset();
  }
}

AudioEngine::AudioEngine() = default;

void AudioEngine::shutdown() {
  reset();
}

void AudioEngine::prepare() {
  if (mStatus.load(std::memory_order_relaxed) == State::Prepared) {
    return;
  }
  onPrepare();
}

void AudioEngine::onPrepare() { setState(State::Prepared); }

std::optional<Error> AudioEngine::start() {
  const State current = mStatus.load(std::memory_order_relaxed);
  if (current == State::Started) {
    MINILOG_DEBUG("The AudioEngine is already started");
    return std::nullopt;
  }
  // A stopped engine and an interrupted/failed one both need a new prepare. A paused engine still
  // has its prepared graph and can resume without reopening the streams.
  if (current == State::Stopped || current == State::Interrupted || current == State::Failed) {
    prepare();
  }
  return onStart();
}

std::optional<Error> AudioEngine::onStart() {
  setState(State::Started);
  return std::nullopt;
}

void AudioEngine::pause() {
  const State current = mStatus.load(std::memory_order_relaxed);
  if (current == State::Paused || current == State::Stopped || current == State::Interrupted ||
          current == State::Failed) {
    MINILOG_DEBUG("The AudioEngine cannot pause from its current state");
    return;
  }
  onPause();
}

void AudioEngine::onPause() { setState(State::Paused); }

void AudioEngine::reset() {
  if (mStatus.load(std::memory_order_relaxed) != State::Stopped) {
    stop();
  }
  onReset();
}

void AudioEngine::onReset() {
  setState(State::Stopped);
  mManualRenderingSampleTime = 0;
}

void AudioEngine::stop() {
  if (mStatus.load(std::memory_order_relaxed) == State::Stopped) {
    MINILOG_DEBUG("The AudioEngine is already stopped");
    return;
  }
  onStop();
}

void AudioEngine::onStop() { setState(State::Stopped); }

std::optional<Error> AudioEngine::recover() {
  stop();
  prepare();
  return start();
}

void AudioEngine::setState(const State state) {
  const State oldState = mStatus.exchange(state, std::memory_order_acq_rel);
  if (oldState == state) {
    return;
  }

  std::vector<std::shared_ptr<Listener>> listeners;
  {
    const std::lock_guard<std::mutex> guard(mListenerLock);
    listeners = mListeners;
  }
  for (const auto& listener: listeners) {
    if (listener) {
      listener->onEngineStateChanged(oldState, state);
    }
  }
}

void AudioEngine::notifyError(const Error& error) {
  std::vector<std::shared_ptr<Listener>> listeners;
  {
    const std::lock_guard<std::mutex> guard(mListenerLock);
    listeners = mListeners;
  }
  for (const auto& listener: listeners) {
    if (listener) {
      listener->onEngineError(error);
    }
  }
}

void AudioEngine::notifyConfigurationChange() {
  std::vector<std::shared_ptr<Listener>> listeners;
  {
    const std::lock_guard<std::mutex> guard(mListenerLock);
    listeners = mListeners;
  }
  for (const auto& listener: listeners) {
    if (listener) {
      listener->onEngineConfigurationChange();
    }
  }
}

void AudioEngine::addListener(const std::shared_ptr<Listener>& listener) {
  if (!listener) {
    return;
  }
  const std::lock_guard<std::mutex> guard(mListenerLock);
  for (const auto& existing: mListeners) {
    if (existing == listener) {
      return;
    }
  }
  mListeners.push_back(listener);
}

void AudioEngine::removeListener(const std::shared_ptr<Listener>& listener) {
  const std::lock_guard<std::mutex> guard(mListenerLock);
  mListeners.erase(std::remove(mListeners.begin(), mListeners.end(), listener), mListeners.end());
}

const std::shared_ptr<AudioInputNode>& AudioEngine::inputNode() {
  mayPrepareInputNode();
  return mInputNode;
}

const std::shared_ptr<AudioOutputNode>& AudioEngine::outputNode() {
  mayPrepareOutputNode();
  return mOutputNode;
}

const std::shared_ptr<AudioMixerNode>& AudioEngine::mainMixerNode() {
  mayPrepareMixerNode();
  return mMainMixerNode;
}

bool AudioEngine::enableManualRenderingMode(const ManualRenderingMode mode,
  const std::optional<AudioFormat>& pcmFormat,
  const AudioFrameCount maximumFrameCount,
  Error** outError) {

  if (isRunning()) {
    MINILOG_ERROR("Failed to enable manual rendering mode: the AudioEngine is still running.");
    return false;
  }

  mManualRenderingModeEnable = true;
  mManualRenderingMode = mode;
  mManualRenderingFormat = pcmFormat;
  mManualRenderingMaximumFrameCount = maximumFrameCount;

  return handleManualRenderingMode();
}

void AudioEngine::disableManualRenderingMode() {
  mManualRenderingModeEnable = false;
  mManualRenderingFormat.reset();
  mManualRenderingMaximumFrameCount = 0;
  mManualRenderingSampleTime = 0;
}

AudioEngine::ManualRenderingStatus
AudioEngine::renderOffline(const AudioFrameCount numberOfFrames,
  std::unique_ptr<AudioPCMBuffer>& toBuffer,
  Error** outError) {
  return ManualRenderingStatus::Error;
}

std::string AudioEngine::toString() const {
  std::stringstream out;

  const auto audioNodes = topologicalOrder();

  out << "{\n";
  if (audioNodes.empty()) {
    out << "attach nodes: [],\n";
  } else {
    out << "attach nodes: [\n";
    for (const auto& node: audioNodes) {
      out << node->getName() << ":" << node->toString() << ",\n";
    }
    out << "],\n";
  }
  out << "}";

  return out.str();
}

} // namespace coral
