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

#include <coral/audio/AudioBuffer.h>
#include <coral/audio/AudioEngine.h>
#include <coral/audio/AudioFormat.h>
#include <coral/audio/AudioMixerNode.h>
#include <coral/audio/AudioPlaybackCoordinator.h>
#include <coral/audio/AudioPlayerNode.h>
#include <coral/audio/AudioSession.h>
#include <coral/audio/AudioSessionAndroid.h>

#include <jni.h>

#include <android/log.h>

#include <cmath>
#include <memory>
#include <mutex>
#include <string>

using namespace coral;

namespace {

constexpr const char* kLogTag = "CoralAudioDemo";

enum class Event : int {
  Log = 0,
  InterruptionTransient = 1,
  InterruptionCanDuck = 2,
  InterruptionPermanent = 3,
  InterruptionEndedResume = 4,
  InterruptionEndedNoResume = 5,
  RouteLost = 6,
  SessionReset = 7,
  SessionState = 8,
};

JavaVM* gJavaVM = nullptr;
jobject gActivity = nullptr;
jmethodID gOnSessionEvent = nullptr;

std::shared_ptr<AudioSession> gSession;
std::shared_ptr<AudioEngine> gEngine;
std::shared_ptr<AudioPlayerNode> gPlayer;
std::shared_ptr<AudioMixerNode> gMixer;
std::shared_ptr<AudioPlaybackCoordinator> gCoordinator;

std::mutex gLock;

JNIEnv* acquireEnv(bool* attached) {
  *attached = false;
  if (gJavaVM == nullptr) {
    return nullptr;
  }
  JNIEnv* env = nullptr;
  const jint result = gJavaVM->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
  if (result == JNI_OK) {
    return env;
  }
  if (result == JNI_EDETACHED && gJavaVM->AttachCurrentThread(&env, nullptr) == JNI_OK) {
    *attached = true;
    return env;
  }
  return nullptr;
}

void releaseEnv(const bool attached) {
  if (attached && gJavaVM != nullptr) {
    gJavaVM->DetachCurrentThread();
  }
}

void notifyJava(const Event event, const std::string& message) {
  __android_log_print(ANDROID_LOG_INFO, kLogTag, "%s", message.c_str());
  if (gActivity == nullptr || gJavaVM == nullptr || gOnSessionEvent == nullptr) {
    return;
  }
  bool attached = false;
  JNIEnv* env = acquireEnv(&attached);
  if (env == nullptr) {
    return;
  }
  jstring text = env->NewStringUTF(message.c_str());
  if (text != nullptr) {
    env->CallVoidMethod(gActivity, gOnSessionEvent, static_cast<jint>(event), text);
    env->DeleteLocalRef(text);
  }
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
  }
  releaseEnv(attached);
}

std::unique_ptr<AudioPCMBuffer> makeToneBuffer() {
  const auto format = AudioFormat::InitStandardFormatWithSampleRate(48000.0, 2);
  if (!format.has_value()) {
    return nullptr;
  }
  constexpr AudioFrameCount frames = 48000;
  auto buffer = AudioPCMBuffer::InitWithPCMFormat(format.value(), frames);
  if (!buffer) {
    return nullptr;
  }
  buffer->setFrameLength(frames);
  auto channels = buffer->floatChannelData();
  if (channels == nullptr) {
    return nullptr;
  }
  const double frequency = 480.0;
  const double amplitude = 0.12;
  for (uint32_t channel = 0; channel < 2; ++channel) {
    for (AudioFrameCount frame = 0; frame < frames; ++frame) {
      const double phase = 2.0 * std::acos(-1.0) * frequency * static_cast<double>(frame) / 48000.0;
      channels[channel][frame] = static_cast<float>(amplitude * std::sin(phase));
    }
  }
  return buffer;
}

void startPlaybackLocked() {
  if (!gCoordinator) {
    return;
  }
  Error* error = nullptr;
  if (!gCoordinator->play(&error)) {
    notifyJava(Event::Log,
            std::string("Playback start failed: ") + (error != nullptr ? error->failureReason : "unknown"));
    delete error;
    return;
  }
  delete error;
  notifyJava(Event::Log, "Playback started.");
}

void pausePlaybackLocked() {
  if (gCoordinator) {
    gCoordinator->pause();
  }
}

class DemoSessionListener final : public AudioSessionListener {
  public:
  void onInterruptionBegan(const AudioInterruptionType type) override {
    const std::lock_guard<std::mutex> guard(gLock);
    switch (type) {
      case AudioInterruptionType::TransientCanDuck:
        notifyJava(Event::InterruptionCanDuck, "Interruption: transient-can-duck.");
        break;
      case AudioInterruptionType::Permanent:
        notifyJava(Event::InterruptionPermanent, "Interruption: permanent.");
        break;
      case AudioInterruptionType::Transient:
      default:
        notifyJava(Event::InterruptionTransient, "Interruption: transient.");
        break;
    }
  }

  void onInterruptionEnded(const bool shouldResume) override {
    notifyJava(shouldResume ? Event::InterruptionEndedResume : Event::InterruptionEndedNoResume,
            std::string("Interruption ended; shouldResume=") + (shouldResume ? "true" : "false"));
  }

  void onRouteChanged(const AudioRouteChangeReason reason, const AudioRoute& previousRoute,
          const AudioRoute& currentRoute) override {
    const bool lost = reason == AudioRouteChangeReason::OldDeviceUnavailable;
    notifyJava(lost ? Event::RouteLost : Event::Log, "Route: " + previousRoute.name + " -> " + currentRoute.name);
  }

  void onSessionDisconnected() override {
    notifyJava(Event::SessionReset, "Session disconnected.");
  }

  void onMediaServicesReset() override {
    notifyJava(Event::SessionReset, "Media services reset; rebuild the audio objects.");
  }

  void onSessionStateChanged(const AudioSessionState oldState, const AudioSessionState newState) override {
    notifyJava(Event::SessionState, "Session state: " + std::to_string(static_cast<int>(oldState)) + " -> " +
                                            std::to_string(static_cast<int>(newState)));
  }
};

class DemoCoordinatorListener final : public AudioPlaybackCoordinator::Listener {
  public:
  void onCoordinatorStateChanged(const AudioPlaybackCoordinator::State oldState,
          const AudioPlaybackCoordinator::State newState) override {
    notifyJava(Event::Log, "Coordinator state: " + std::to_string(static_cast<int>(oldState)) + " -> " +
                                   std::to_string(static_cast<int>(newState)));
  }

  void onCoordinatorError(const Error& error) override {
    notifyJava(Event::Log, "Coordinator error: " + error.failureReason);
  }
};

std::shared_ptr<DemoSessionListener> gListener;
std::shared_ptr<DemoCoordinatorListener> gCoordinatorListener;

} // namespace anonymous

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_MainActivity_nativeInit(JNIEnv* env, jobject activity,
        jobject context) {
  if (activity == nullptr || context == nullptr) {
    return;
  }

  env->GetJavaVM(&gJavaVM);
  if (gActivity != nullptr) {
    env->DeleteGlobalRef(gActivity);
  }
  gActivity = env->NewGlobalRef(activity);
  jclass activityClass = env->GetObjectClass(activity);
  gOnSessionEvent = env->GetMethodID(activityClass, "onSessionEvent", "(ILjava/lang/String;)V");
  env->DeleteLocalRef(activityClass);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
  }

  SetAndroidAudioSessionContext(env, context);

  const std::lock_guard<std::mutex> guard(gLock);
  gSession = AudioSession::Create();
  gListener = std::make_shared<DemoSessionListener>();
  gSession->addListener(gListener);

  AudioSessionConfiguration configuration;
  configuration.usage = AudioUsage::Media;
  Error* error = nullptr;
  if (!gSession->configure(configuration, &error)) {
    notifyJava(Event::Log,
            std::string("Session configure failed: ") + (error != nullptr ? error->failureReason : "unknown"));
    delete error;
    return;
  }
  delete error;
  error = nullptr;

  gCoordinator.reset();
  gEngine = AudioEngine::Create();
  gPlayer = std::make_shared<AudioPlayerNode>();
  gEngine->attachNode(gPlayer);
  gMixer = gEngine->mainMixerNode();

  const auto format = AudioFormat::InitStandardFormatWithSampleRate(48000.0, 2);
  if (format.has_value()) {
    gEngine->connect(gPlayer, gMixer, format);
  }
  auto tone = makeToneBuffer();
  if (tone) {
    gPlayer->scheduleBuffer(std::move(tone), std::nullopt, AudioPlayerNode::BufferOptions::kBufferLoops,
            AudioPlayerNode::CompletionHandler{});
    notifyJava(Event::Log, "CoralAudio tone buffer scheduled: 480 Hz, 1 second, looping.");
  } else {
    notifyJava(Event::Log, "Could not create the CoralAudio tone buffer.");
  }
  gEngine->prepare();
  gCoordinator = AudioPlaybackCoordinator::Create(gSession, gEngine, gMixer, gPlayer);
  if (gCoordinator) {
    gCoordinatorListener = std::make_shared<DemoCoordinatorListener>();
    gCoordinator->addListener(gCoordinatorListener);
    notifyJava(Event::Log, "AudioPlaybackCoordinator is handling session policy.");
  } else {
    notifyJava(Event::Log, "Could not create the AudioPlaybackCoordinator.");
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_MainActivity_nativePlayPause(JNIEnv* /* env */,
        jobject /* activity */) {
  const std::lock_guard<std::mutex> guard(gLock);
  if (gCoordinator && gCoordinator->isPlaying()) {
    pausePlaybackLocked();
  } else {
    startPlaybackLocked();
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_MainActivity_nativeSimulateInterruption(JNIEnv* /* env */,
        jobject /* activity */, jint type) {
  const std::lock_guard<std::mutex> guard(gLock);
  if (gSession) {
    notifyJava(Event::Log, "Inject: interruption.");
    gSession->simulateInterruption(static_cast<AudioInterruptionType>(type), true);
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_MainActivity_nativeSimulateInterruptionEnded(
        JNIEnv* /* env */, jobject /* activity */) {
  const std::lock_guard<std::mutex> guard(gLock);
  if (gSession) {
    notifyJava(Event::Log, "Inject: interruption ended.");
    gSession->simulateInterruptionEnded(true);
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_MainActivity_nativeSimulateRouteLoss(JNIEnv* /* env */,
        jobject /* activity */) {
  const std::lock_guard<std::mutex> guard(gLock);
  if (gSession) {
    AudioRoute previous;
    previous.name = "Headphones";
    previous.isHeadphones = true;
    AudioRoute current;
    current.name = "Speaker";
    notifyJava(Event::Log, "Inject: old device unavailable.");
    gSession->simulateRouteChange(AudioRouteChangeReason::OldDeviceUnavailable, previous, current);
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_MainActivity_nativeSimulateReset(JNIEnv* /* env */,
        jobject /* activity */) {
  const std::lock_guard<std::mutex> guard(gLock);
  if (gSession) {
    notifyJava(Event::Log, "Inject: media services reset.");
    gSession->simulateMediaServicesReset();
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_MainActivity_nativeToggleSession(JNIEnv* /* env */,
        jobject /* activity */) {
  const std::lock_guard<std::mutex> guard(gLock);
  if (!gSession) {
    return;
  }
  if (gSession->state() == AudioSessionState::Active) {
    gSession->deactivate();
    notifyJava(Event::Log, "Session deactivated.");
  } else {
    Error* error = nullptr;
    if (gSession->activate(&error)) {
      notifyJava(Event::Log, "Session activated.");
    } else {
      notifyJava(Event::Log,
              std::string("Session activate failed: ") + (error != nullptr ? error->failureReason : "unknown"));
    }
    delete error;
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_MainActivity_nativeShutdown(JNIEnv* env,
        jobject /* activity */) {
  {
    const std::lock_guard<std::mutex> guard(gLock);
    gCoordinator.reset();
    gCoordinatorListener.reset();
    if (gSession && gListener) {
      gSession->removeListener(gListener);
    }
    if (gSession) {
      gSession->deactivate();
    }
    if (gEngine) {
      gEngine->stop();
      if (gPlayer) {
        gPlayer->stop();
      }
    }
    gPlayer.reset();
    gMixer.reset();
    gEngine.reset();
    gListener.reset();
    gSession.reset();
  }
  if (gActivity != nullptr) {
    env->DeleteGlobalRef(gActivity);
    gActivity = nullptr;
  }
  gOnSessionEvent = nullptr;
}
