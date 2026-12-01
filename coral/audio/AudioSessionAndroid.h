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

#ifndef CORAL_AUDIO_AUDIO_SESSION_ANDROID_H
#define CORAL_AUDIO_AUDIO_SESSION_ANDROID_H

#if defined(__ANDROID__)

#include <jni.h>

namespace coral {

/**
 * Registers the Android Context the AudioSession backend uses to reach AudioManager.
 *
 * An Android application has to call this once from a JNI method before it creates an
 * AudioSession. The Context is retained for the lifetime of the process.
 */
void SetAndroidAudioSessionContext(JNIEnv* env, jobject context);

} // namespace coral

#endif // __ANDROID__

#endif // CORAL_AUDIO_AUDIO_SESSION_ANDROID_H
