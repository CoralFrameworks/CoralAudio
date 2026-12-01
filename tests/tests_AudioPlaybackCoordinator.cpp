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

#include <coral/audio/AudioEngine.h>
#include <coral/audio/AudioFormat.h>
#include <coral/audio/AudioMixerNode.h>
#include <coral/audio/AudioPlaybackCoordinator.h>
#include <coral/audio/AudioPlayerNode.h>
#include <coral/audio/AudioSession.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <thread>

using namespace coral;

namespace {

constexpr uint64_t kSampleRate = 48000;
constexpr uint32_t kChannels = 2;
int gChecks = 0;
int gFailures = 0;

void check(const bool condition, const char* description) {
  ++gChecks;
  if (condition) {
    std::printf("  ok   %s\n", description);
  } else {
    ++gFailures;
    std::printf("  FAIL %s\n", description);
  }
}

AudioFormat makeFloatFormat() { return AudioFormat::InitStandardFormatWithSampleRate(kSampleRate, kChannels).value(); }

std::unique_ptr<AudioPCMBuffer> makeConstantBuffer(const AudioFormat& format, const AudioFrameCount frames,
        const float value) {
  auto buffer = AudioPCMBuffer::InitWithPCMFormat(format, frames);
  if (buffer != nullptr) {
    auto* const* channels = buffer->floatChannelData();
    const auto channelCount = format.getChannelCount();
    const auto stride = buffer->getStride();
    for (uint32_t c = 0; c < channelCount; ++c) {
      for (AudioFrameCount f = 0; f < frames; ++f) {
        channels[c][static_cast<size_t>(f) * stride] = value;
      }
    }
    buffer->setFrameLength(frames);
  }
  return buffer;
}

template<typename Predicate>
bool waitFor(const Predicate& predicate, const int timeoutMillis = 1000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMillis);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return predicate();
}

class CoordinatorListener final : public AudioPlaybackCoordinator::Listener {
  public:
  void onCoordinatorStateChanged(const AudioPlaybackCoordinator::State oldState,
          const AudioPlaybackCoordinator::State newState) override {
    mTransitions.emplace_back(oldState, newState);
  }

  [[nodiscard]] size_t count() const { return mTransitions.size(); }

  private:
  std::vector<std::pair<AudioPlaybackCoordinator::State, AudioPlaybackCoordinator::State>> mTransitions;
};

void testPlaybackCoordinator() {
  std::printf("playback coordinator\n");

  const auto format = makeFloatFormat();
  auto engine = AudioEngine::Create();
  Error* error = nullptr;
  check(engine->enableManualRenderingMode(AudioEngine::ManualRenderingMode::Offline, format, 1024, &error),
          "the engine accepts offline manual rendering");
  delete error;

  const auto mixer = engine->mainMixerNode();
  const auto player = std::make_shared<AudioPlayerNode>();
  engine->attachNode(player);
  engine->connect(player, mixer, format);
  player->scheduleBuffer(makeConstantBuffer(format, 1024, 0.25f), std::nullopt,
          AudioPlayerNode::BufferOptions::kBufferLoops, AudioPlayerNode::CompletionCallbackType::kRendered, nullptr);
  player->prepare(1024);

  auto session = AudioSession::Create();
  check(session->configure({ AudioUsage::Media, false, false }, &error), "the session accepts the media policy");
  delete error;

  auto coordinator = AudioPlaybackCoordinator::Create(session, engine, mixer, player);
  check(coordinator != nullptr, "the coordinator is created");
  auto listener = std::make_shared<CoordinatorListener>();
  coordinator->addListener(listener);

  Error* playError = nullptr;
  check(coordinator->play(&playError), "play starts the engine and player");
  delete playError;
  check(coordinator->state() == AudioPlaybackCoordinator::State::Playing, "the coordinator is Playing");
  check(engine->isRunning(), "the engine runs");
  check(player->isPlaying(), "the player runs");

  session->simulateInterruption(AudioInterruptionType::Transient);
  check(waitFor([&] { return coordinator->state() == AudioPlaybackCoordinator::State::Interrupted; }),
          "a transient interruption pauses the coordinator");
  check(!engine->isRunning(), "the engine is paused by the interruption");
  check(!player->isPlaying(), "the player is paused by the interruption");

  session->simulateInterruptionEnded(true);
  check(waitFor([&] { return coordinator->state() == AudioPlaybackCoordinator::State::Playing; }),
          "the coordinator resumes after a transient interruption");
  check(engine->isRunning(), "the engine runs again");
  check(player->isPlaying(), "the player runs again");

  session->simulateInterruption(AudioInterruptionType::TransientCanDuck);
  check(waitFor([&] { return coordinator->state() == AudioPlaybackCoordinator::State::Ducking; }),
          "a can-duck interruption enters Ducking");
  check(std::abs(mixer->getOutputVolume() - 0.2F) < 1e-6F, "the mixer is ducked");
  check(engine->isRunning(), "the engine keeps running while ducked");
  check(player->isPlaying(), "the player keeps running while ducked");

  session->simulateInterruptionEnded(true);
  check(waitFor([&] { return coordinator->state() == AudioPlaybackCoordinator::State::Playing; }),
          "the coordinator restores Playing after ducking");
  check(std::abs(mixer->getOutputVolume() - 1.0F) < 1e-6F, "the mixer volume is restored");

  session->simulateRouteChange(AudioRouteChangeReason::OldDeviceUnavailable);
  check(waitFor([&] { return coordinator->state() == AudioPlaybackCoordinator::State::Paused; }),
          "losing the output route pauses the coordinator");
  check(!engine->isRunning(), "the engine is paused after the route loss");
  check(!player->isPlaying(), "the player is paused after the route loss");

  check(coordinator->play(), "play resumes after the route loss");
  check(coordinator->state() == AudioPlaybackCoordinator::State::Playing, "the coordinator is Playing again");

  coordinator->stop();
  check(coordinator->state() == AudioPlaybackCoordinator::State::Stopped, "stop moves the coordinator to Stopped");
  check(!engine->isRunning(), "stop stops the engine");
  check(listener->count() >= 6, "the coordinator listener saw the transitions");

  coordinator->removeListener(listener);
  coordinator.reset();
  engine->stop();
  engine->disableManualRenderingMode();
  AudioEngine::Destroy(engine);
}

} // namespace

int main(int, char**) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);

  testPlaybackCoordinator();

  std::printf("\n%d checks, %d failures\n", gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}
