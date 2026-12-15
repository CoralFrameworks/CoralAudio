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

#include <TargetConditionals.h>

#if TARGET_OS_IPHONE

#import <AVFoundation/AVFoundation.h>

#include <minilog/log.h>

namespace coral {

namespace {

std::string toString(NSString* value) {
  if (value == nil) {
    return {};
  }
  return std::string(value.UTF8String != nullptr ? value.UTF8String : "");
}

bool isBluetoothPort(AVAudioSessionPort port) {
  return [port isEqualToString:AVAudioSessionPortBluetoothA2DP] ||
         [port isEqualToString:AVAudioSessionPortBluetoothHFP] || [port isEqualToString:AVAudioSessionPortBluetoothLE];
}

bool isHeadphonesPort(AVAudioSessionPort port) {
  return [port isEqualToString:AVAudioSessionPortHeadphones] || isBluetoothPort(port);
}

AudioRoute routeFromDescription(AVAudioSessionRouteDescription* description) {
  AudioRoute route;
  if (description == nil || description.outputs.count == 0) {
    return route;
  }
  AVAudioSessionPortDescription* output = description.outputs.firstObject;
  route.name = toString(output.portName);
  route.isBluetooth = isBluetoothPort(output.portType);
  route.isHeadphones = isHeadphonesPort(output.portType);
  return route;
}

AudioRouteChangeReason mapRouteChangeReason(AVAudioSessionRouteChangeReason reason) {
  switch (reason) {
    case AVAudioSessionRouteChangeReasonOldDeviceUnavailable:
      return AudioRouteChangeReason::OldDeviceUnavailable;
    case AVAudioSessionRouteChangeReasonNewDeviceAvailable:
      return AudioRouteChangeReason::NewDeviceAvailable;
    case AVAudioSessionRouteChangeReasonCategoryChange:
      return AudioRouteChangeReason::CategoryChange;
    case AVAudioSessionRouteChangeReasonOverride:
      return AudioRouteChangeReason::Override;
    default:
      return AudioRouteChangeReason::Unknown;
  }
}

} // namespace anonymous

class AudioSessionDarwinBackend final : public AudioSessionBackend {
  public:
  AudioSessionDarwinBackend() {
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    mInterruptionObserver = [[center addObserverForName:AVAudioSessionInterruptionNotification
                                                 object:nil
                                                  queue:nil
                                             usingBlock:^(NSNotification* note) {
                                               @autoreleasepool {
                                                 handleInterruption(note);
                                               }
                                             }] retain];
    mRouteObserver = [[center addObserverForName:AVAudioSessionRouteChangeNotification
                                          object:nil
                                           queue:nil
                                      usingBlock:^(NSNotification* note) {
                                        @autoreleasepool {
                                          handleRouteChange(note);
                                        }
                                      }] retain];
    mMediaServicesResetObserver = [[center addObserverForName:AVAudioSessionMediaServicesWereResetNotification
                                                       object:nil
                                                        queue:nil
                                                   usingBlock:^(NSNotification* /* note */) {
                                                     @autoreleasepool {
                                                       AudioSessionBackendEvent event;
                                                       event.type = AudioSessionBackendEventType::MediaServicesReset;
                                                       emitEvent(std::move(event));
                                                     }
                                                   }] retain];
    mMediaServicesLostObserver = [[center addObserverForName:AVAudioSessionMediaServicesWereLostNotification
                                                      object:nil
                                                       queue:nil
                                                  usingBlock:^(NSNotification* /* note */) {
                                                    @autoreleasepool {
                                                      AudioSessionBackendEvent event;
                                                      event.type = AudioSessionBackendEventType::SessionDisconnected;
                                                      emitEvent(std::move(event));
                                                    }
                                                  }] retain];
  }

  ~AudioSessionDarwinBackend() override {
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    if (mInterruptionObserver != nil) {
      [center removeObserver:mInterruptionObserver];
      [mInterruptionObserver release];
      mInterruptionObserver = nil;
    }
    if (mRouteObserver != nil) {
      [center removeObserver:mRouteObserver];
      [mRouteObserver release];
      mRouteObserver = nil;
    }
    if (mMediaServicesResetObserver != nil) {
      [center removeObserver:mMediaServicesResetObserver];
      [mMediaServicesResetObserver release];
      mMediaServicesResetObserver = nil;
    }
    if (mMediaServicesLostObserver != nil) {
      [center removeObserver:mMediaServicesLostObserver];
      [mMediaServicesLostObserver release];
      mMediaServicesLostObserver = nil;
    }
  }

  bool configure(const AudioSessionConfiguration& configuration, std::string* outError) override {
    AVAudioSession* session = [AVAudioSession sharedInstance];
    NSString* category = AVAudioSessionCategoryPlayback;
    NSString* mode = AVAudioSessionModeDefault;
    AVAudioSessionCategoryOptions options = 0;

    switch (configuration.usage) {
      case AudioUsage::Ambient:
        category = AVAudioSessionCategoryAmbient;
        break;
      case AudioUsage::Recording:
        category = AVAudioSessionCategoryPlayAndRecord;
        break;
      case AudioUsage::VoiceCommunication:
        category = AVAudioSessionCategoryPlayAndRecord;
        mode = AVAudioSessionModeVoiceChat;
        options |= AVAudioSessionCategoryOptionDefaultToSpeaker;
        break;
      case AudioUsage::Movie:
        category = AVAudioSessionCategoryPlayback;
        mode = AVAudioSessionModeMoviePlayback;
        break;
      case AudioUsage::Media:
      default:
        category = AVAudioSessionCategoryPlayback;
        break;
    }

    if (configuration.mixWithOthers) {
      options |= AVAudioSessionCategoryOptionMixWithOthers;
    }
    if (configuration.duckOthers) {
      options |= AVAudioSessionCategoryOptionDuckOthers;
    }

    NSError* error = nil;
    if (![session setCategory:category mode:mode options:options error:&error]) {
      if (outError != nullptr) {
        *outError = toString(error.localizedDescription);
      }
      return false;
    }
    mConfiguration = configuration;
    return true;
  }

  bool activate(std::string* outError) override {
    NSError* error = nil;
    if (![[AVAudioSession sharedInstance] setActive:YES error:&error]) {
      if (outError != nullptr) {
        *outError = toString(error.localizedDescription);
      }
      return false;
    }
    return true;
  }

  void deactivate() override {
    NSError* error = nil;
    if (![[AVAudioSession sharedInstance] setActive:NO
                                        withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation
                                              error:&error]) {
      MINILOG_WARN("AVAudioSession deactivation failed: {}", toString(error.localizedDescription));
    }
  }

  [[nodiscard]] AudioRoute currentRoute() const override {
    return routeFromDescription([AVAudioSession sharedInstance].currentRoute);
  }

  private:
  void handleInterruption(NSNotification* note) {
    const NSNumber* type = (NSNumber*) note.userInfo[AVAudioSessionInterruptionTypeKey];
    if (type == nil) {
      return;
    }
    if (type.unsignedIntegerValue == AVAudioSessionInterruptionTypeBegan) {
      AudioSessionBackendEvent event;
      event.type = AudioSessionBackendEventType::InterruptionBegan;
      event.interruptionType = AudioInterruptionType::Transient;
      emitEvent(std::move(event));
      return;
    }

    const NSNumber* options = (NSNumber*) note.userInfo[AVAudioSessionInterruptionOptionKey];
    const bool shouldResume =
            options != nil && (options.unsignedIntegerValue & AVAudioSessionInterruptionOptionShouldResume) != 0;
    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::InterruptionEnded;
    event.shouldResume = shouldResume;
    emitEvent(std::move(event));
  }

  void handleRouteChange(NSNotification* note) {
    const NSNumber* reasonNumber = (NSNumber*) note.userInfo[AVAudioSessionRouteChangeReasonKey];
    const auto reason = reasonNumber != nil ? mapRouteChangeReason(static_cast<AVAudioSessionRouteChangeReason>(
                                                      reasonNumber.unsignedIntegerValue))
                                            : AudioRouteChangeReason::Unknown;
    AVAudioSessionRouteDescription* previous =
            (AVAudioSessionRouteDescription*) note.userInfo[AVAudioSessionRouteChangePreviousRouteKey];

    AudioSessionBackendEvent event;
    event.type = AudioSessionBackendEventType::RouteChanged;
    event.routeChangeReason = reason;
    event.previousRoute = routeFromDescription(previous);
    event.currentRoute = currentRoute();
    emitEvent(std::move(event));
  }

  AudioSessionConfiguration mConfiguration;
  id mInterruptionObserver = nil;
  id mRouteObserver = nil;
  id mMediaServicesResetObserver = nil;
  id mMediaServicesLostObserver = nil;
};

std::unique_ptr<AudioSessionBackend> CreateAudioSessionBackend() {
  return std::make_unique<AudioSessionDarwinBackend>();
}

} // namespace coral


#endif // TARGET_OS_IPHONE
