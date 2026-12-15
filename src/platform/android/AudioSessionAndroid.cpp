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

#include "private/audio/AudioSessionBackend.h"

#include <coral/audio/AudioSessionAndroid.h>

#include <jni.h>

#include <minilog/log.h>

#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace coral {

class AudioSessionAndroidBackend;

namespace {

std::mutex gInitLock;
JavaVM* gJavaVM = nullptr;
jobject gContext = nullptr;
jclass gBridgeClass = nullptr;

jmethodID gBridgeConstructor = nullptr;
jmethodID gBridgeActivate = nullptr;
jmethodID gBridgeDeactivate = nullptr;
jmethodID gBridgeRouteName = nullptr;
jmethodID gBridgeRouteIsBluetooth = nullptr;
jmethodID gBridgeRouteIsHeadphones = nullptr;

std::mutex gRegistryLock;
std::unordered_map<jlong, AudioSessionAndroidBackend*> gRegistry;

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

bool readJavaException(JNIEnv* env, std::string* outError, const char* operation) {
  if (!env->ExceptionCheck()) {
    return false;
  }
  env->ExceptionDescribe();
  env->ExceptionClear();
  if (outError != nullptr) {
    *outError = std::string(operation) + " failed with a Java exception";
  }
  return true;
}

std::string toStdString(JNIEnv* env, jstring value) {
  if (value == nullptr) {
    return {};
  }
  const char* chars = env->GetStringUTFChars(value, nullptr);
  if (chars == nullptr) {
    return {};
  }
  std::string result(chars);
  env->ReleaseStringUTFChars(value, chars);
  return result;
}

int usageToJava(const AudioUsage usage) {
  switch (usage) {
    case AudioUsage::Movie:
      return 1;
    case AudioUsage::VoiceCommunication:
      return 2;
    case AudioUsage::Recording:
      return 3;
    case AudioUsage::Ambient:
      return 4;
    case AudioUsage::Media:
    default:
      return 0;
  }
}

} // namespace anonymous

void SetAndroidAudioSessionContext(JNIEnv* env, jobject context) {
  if (env == nullptr || context == nullptr) {
    return;
  }
  const std::lock_guard<std::mutex> guard(gInitLock);

  if (gContext != nullptr) {
    env->DeleteGlobalRef(gContext);
    gContext = nullptr;
  }
  if (gBridgeClass != nullptr) {
    env->DeleteGlobalRef(gBridgeClass);
    gBridgeClass = nullptr;
  }

  env->GetJavaVM(&gJavaVM);
  gContext = env->NewGlobalRef(context);

  jclass localClass = env->FindClass("com/coral/audio/demo/AudioSessionBridge");
  if (localClass == nullptr) {
    MINILOG_ERROR("AudioSession: class com.coral.audio.demo.AudioSessionBridge was not found");
    env->ExceptionClear();
    return;
  }
  gBridgeClass = static_cast<jclass>(env->NewGlobalRef(localClass));
  env->DeleteLocalRef(localClass);

  gBridgeConstructor = env->GetMethodID(gBridgeClass, "<init>", "(Landroid/content/Context;JIZZ)V");
  gBridgeActivate = env->GetMethodID(gBridgeClass, "activate", "()Z");
  gBridgeDeactivate = env->GetMethodID(gBridgeClass, "deactivate", "()V");
  gBridgeRouteName = env->GetMethodID(gBridgeClass, "currentRouteName", "()Ljava/lang/String;");
  gBridgeRouteIsBluetooth = env->GetMethodID(gBridgeClass, "currentRouteIsBluetooth", "()Z");
  gBridgeRouteIsHeadphones = env->GetMethodID(gBridgeClass, "currentRouteIsHeadphones", "()Z");
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
    MINILOG_ERROR("AudioSession: the Android bridge methods are missing");
  }
}

class AudioSessionAndroidBackend final : public AudioSessionBackend {
  public:
  AudioSessionAndroidBackend() {
    const std::lock_guard<std::mutex> guard(gRegistryLock);
    gRegistry[reinterpret_cast<jlong>(this)] = this;
  }

  ~AudioSessionAndroidBackend() override {
    deactivate();
    releaseBridge();
    {
      const std::lock_guard<std::mutex> guard(gRegistryLock);
      gRegistry.erase(reinterpret_cast<jlong>(this));
    }
  }

  bool configure(const AudioSessionConfiguration& configuration, std::string* outError) override {
    const std::lock_guard<std::mutex> guard(mLock);
    mConfiguration = configuration;
    releaseBridgeLocked();
    if (gJavaVM == nullptr || gContext == nullptr || gBridgeClass == nullptr) {
      if (outError != nullptr) {
        *outError = "AudioSession::SetAndroidAudioSessionContext was not called before configure";
      }
      return false;
    }
    return true;
  }

  bool activate(std::string* outError) override {
    const std::lock_guard<std::mutex> guard(mLock);
    if (!ensureBridgeLocked(outError)) {
      return false;
    }

    bool attached = false;
    JNIEnv* env = acquireEnv(&attached);
    if (env == nullptr) {
      if (outError != nullptr) {
        *outError = "could not attach to the Java VM";
      }
      return false;
    }

    const jboolean result = env->CallBooleanMethod(mBridge, gBridgeActivate);
    const bool failed = readJavaException(env, outError, "AudioManager requestAudioFocus");
    releaseEnv(attached);
    if (failed) {
      return false;
    }
    if (result != JNI_TRUE) {
      if (outError != nullptr) {
        *outError = "Android did not grant audio focus";
      }
      return false;
    }
    return true;
  }

  void deactivate() override {
    const std::lock_guard<std::mutex> guard(mLock);
    if (mBridge == nullptr) {
      return;
    }
    bool attached = false;
    JNIEnv* env = acquireEnv(&attached);
    if (env != nullptr) {
      env->CallVoidMethod(mBridge, gBridgeDeactivate);
      std::string ignored;
      readJavaException(env, &ignored, "AudioManager abandonAudioFocus");
      releaseEnv(attached);
    }
  }

  [[nodiscard]] AudioRoute currentRoute() const override {
    const std::lock_guard<std::mutex> guard(mLock);
    if (mBridge == nullptr) {
      return mLastRoute;
    }
    bool attached = false;
    JNIEnv* env = acquireEnv(&attached);
    if (env == nullptr) {
      return mLastRoute;
    }

    AudioRoute route;
    jstring name = static_cast<jstring>(env->CallObjectMethod(mBridge, gBridgeRouteName));
    if (!readJavaException(env, nullptr, "AudioManager current route")) {
      route.name = toStdString(env, name);
      route.isBluetooth = env->CallBooleanMethod(mBridge, gBridgeRouteIsBluetooth) == JNI_TRUE;
      route.isHeadphones = env->CallBooleanMethod(mBridge, gBridgeRouteIsHeadphones) == JNI_TRUE;
    }
    if (name != nullptr) {
      env->DeleteLocalRef(name);
    }
    releaseEnv(attached);
    mLastRoute = route;
    return route;
  }

  void onFocusChange(const int focusChange) {
    AudioSessionBackendEvent event;
    switch (focusChange) {
      case 1: // AUDIOFOCUS_GAIN
        event.type = AudioSessionBackendEventType::InterruptionEnded;
        event.shouldResume = true;
        break;
      case -1: // AUDIOFOCUS_LOSS
        event.type = AudioSessionBackendEventType::InterruptionBegan;
        event.interruptionType = AudioInterruptionType::Permanent;
        break;
      case -2: // AUDIOFOCUS_LOSS_TRANSIENT
        event.type = AudioSessionBackendEventType::InterruptionBegan;
        event.interruptionType = AudioInterruptionType::Transient;
        break;
      case -3: // AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK
        event.type = AudioSessionBackendEventType::InterruptionBegan;
        event.interruptionType = AudioInterruptionType::TransientCanDuck;
        break;
      default:
        return;
    }
    emitEvent(std::move(event));
  }

  void onRouteChange(const int reason, std::string routeName) {
    AudioRoute previous = mLastRoute;
    AudioRoute current;
    current.name = std::move(routeName);
    {
      const std::lock_guard<std::mutex> guard(mLock);
      current.isBluetooth = mLastRoute.isBluetooth;
      current.isHeadphones = mLastRoute.isHeadphones;
      mLastRoute = current;
    }
    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::RouteChanged;
    event.routeChangeReason =
            reason == 1 ? AudioRouteChangeReason::NewDeviceAvailable : AudioRouteChangeReason::OldDeviceUnavailable;
    event.previousRoute = previous;
    event.currentRoute = current;
    emitEvent(std::move(event));
  }

  private:
  bool ensureBridgeLocked(std::string* outError) {
    if (mBridge != nullptr) {
      return true;
    }
    if (gJavaVM == nullptr || gContext == nullptr || gBridgeClass == nullptr || gBridgeConstructor == nullptr) {
      if (outError != nullptr) {
        *outError = "AudioSession::SetAndroidAudioSessionContext was not called before activate";
      }
      return false;
    }

    bool attached = false;
    JNIEnv* env = acquireEnv(&attached);
    if (env == nullptr) {
      if (outError != nullptr) {
        *outError = "could not attach to the Java VM";
      }
      return false;
    }

    jobject local = env->NewObject(gBridgeClass, gBridgeConstructor, gContext, reinterpret_cast<jlong>(this),
            static_cast<jint>(usageToJava(mConfiguration.usage)), static_cast<jboolean>(mConfiguration.mixWithOthers),
            static_cast<jboolean>(mConfiguration.duckOthers));
    const bool failed = readJavaException(env, outError, "AudioSessionBridge constructor");
    if (!failed && local != nullptr) {
      mBridge = env->NewGlobalRef(local);
    }
    if (local != nullptr) {
      env->DeleteLocalRef(local);
    }
    releaseEnv(attached);
    return !failed && mBridge != nullptr;
  }

  void releaseBridgeLocked() {
    if (mBridge == nullptr) {
      return;
    }
    bool attached = false;
    JNIEnv* env = acquireEnv(&attached);
    if (env != nullptr) {
      env->DeleteGlobalRef(mBridge);
      releaseEnv(attached);
    }
    mBridge = nullptr;
  }

  void releaseBridge() {
    const std::lock_guard<std::mutex> guard(mLock);
    releaseBridgeLocked();
  }

  mutable std::mutex mLock;
  AudioSessionConfiguration mConfiguration;
  jobject mBridge = nullptr;
  mutable AudioRoute mLastRoute;
};

namespace {

AudioSessionAndroidBackend* findBackend(const jlong handle) {
  const std::lock_guard<std::mutex> guard(gRegistryLock);
  const auto it = gRegistry.find(handle);
  return it != gRegistry.end() ? it->second : nullptr;
}

} // namespace anonymous

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_AudioSessionBridge_nativeOnFocusChange(JNIEnv* /* env */,
        jclass /* clazz */, jlong handle, jint focusChange) {
  if (auto* backend = findBackend(handle)) {
    backend->onFocusChange(focusChange);
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_coral_audio_demo_AudioSessionBridge_nativeOnRouteChange(JNIEnv* env,
        jclass /* clazz */, jlong handle, jint reason, jstring routeName) {
  if (auto* backend = findBackend(handle)) {
    backend->onRouteChange(reason, toStdString(env, routeName));
  }
}

std::unique_ptr<AudioSessionBackend> CreateAudioSessionBackend() {
  return std::make_unique<AudioSessionAndroidBackend>();
}

} // namespace coral
