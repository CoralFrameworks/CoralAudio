package com.coral.audio.demo;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Build;

/**
 * The Java half of the CoralAudio Android AudioSession backend.
 *
 * AudioManager focus and device callbacks live in Java; the native AudioSession owns the state
 * machine and the playback policy. The class name and the two native method symbols are part of
 * the contract with src/platform/android/AudioSessionAndroid.cpp.
 */
public final class AudioSessionBridge {
  private final Context context;
  private final AudioManager audioManager;
  private long handle;
  private final int usage;
  private final boolean mixWithOthers;
  private final boolean duckOthers;

  private AudioFocusRequest focusRequest;
  private boolean activated;

  private final AudioManager.OnAudioFocusChangeListener focusListener =
    focusChange -> nativeOnFocusChange(handle, focusChange);

  private final AudioDeviceCallback deviceCallback = new AudioDeviceCallback() {
    @Override
    public void onAudioDevicesAdded(AudioDeviceInfo[] addedDevices) {
      nativeOnRouteChange(handle, 1, currentRouteName());
    }

    @Override
    public void onAudioDevicesRemoved(AudioDeviceInfo[] removedDevices) {
      nativeOnRouteChange(handle, 2, currentRouteName());
    }
  };

  private final BroadcastReceiver noisyReceiver = new BroadcastReceiver() {
    @Override
    public void onReceive(Context receiverContext, Intent intent) {
      if (AudioManager.ACTION_AUDIO_BECOMING_NOISY.equals(intent.getAction())) {
        nativeOnRouteChange(handle, 2, currentRouteName());
      }
    }
  };

  public AudioSessionBridge(Context context,
      long handle,
      int usage,
      boolean mixWithOthers,
      boolean duckOthers) {
    this.context = context.getApplicationContext();
    this.audioManager = (AudioManager) this.context.getSystemService(Context.AUDIO_SERVICE);
    this.handle = handle;
    this.usage = usage;
    this.mixWithOthers = mixWithOthers;
    this.duckOthers = duckOthers;
  }

  public boolean activate() {
    if (activated) {
      return true;
    }

    if (focusRequest == null) {
      focusRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
        .setAudioAttributes(audioAttributes())
        .setWillPauseWhenDucked(false)
        .setOnAudioFocusChangeListener(focusListener)
        .build();
    }

    final int result = audioManager.requestAudioFocus(focusRequest);
    if (result != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) {
      return false;
    }

    audioManager.registerAudioDeviceCallback(deviceCallback, null);
    registerNoisyReceiver();
    activated = true;
    return true;
  }

  public void deactivate() {
    if (!activated) {
      return;
    }
    try {
      audioManager.unregisterAudioDeviceCallback(deviceCallback);
    } catch (IllegalArgumentException ignored) {
      // The callback was not registered, or the service is going away.
    }
    try {
      context.unregisterReceiver(noisyReceiver);
    } catch (IllegalArgumentException ignored) {
      // The receiver was not registered.
    }
    if (focusRequest != null) {
      audioManager.abandonAudioFocusRequest(focusRequest);
    }
    activated = false;
  }

  public String currentRouteName() {
    final AudioDeviceInfo[] devices = audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS);
    if (devices.length == 0) {
      return "unknown";
    }
    // Android has no single "current route" query before API 31. Report the first output device;
    // the type flags below scan all of them so the demo can still classify bluetooth/headphones.
    return devices[0].getProductName().toString();
  }

  public boolean currentRouteIsBluetooth() {
    return hasDeviceType(AudioDeviceInfo.TYPE_BLUETOOTH_A2DP)
      || hasDeviceType(AudioDeviceInfo.TYPE_BLUETOOTH_SCO)
      || hasDeviceType(AudioDeviceInfo.TYPE_BLE_HEADSET)
      || hasDeviceType(AudioDeviceInfo.TYPE_BLE_SPEAKER);
  }

  public boolean currentRouteIsHeadphones() {
    return hasDeviceType(AudioDeviceInfo.TYPE_WIRED_HEADPHONES)
      || hasDeviceType(AudioDeviceInfo.TYPE_WIRED_HEADSET)
      || hasDeviceType(AudioDeviceInfo.TYPE_USB_HEADSET)
      || currentRouteIsBluetooth();
  }

  private boolean hasDeviceType(int type) {
    for (AudioDeviceInfo device : audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS)) {
      if (device.getType() == type) {
        return true;
      }
    }
    return false;
  }

  private AudioAttributes audioAttributes() {
    final AudioAttributes.Builder builder = new AudioAttributes.Builder();
    switch (usage) {
      case 1: // Movie
        builder.setUsage(AudioAttributes.USAGE_MEDIA)
          .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE);
        break;
      case 2: // VoiceCommunication
        builder.setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
          .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH);
        break;
      case 3: // Recording
      case 4: // Ambient
      case 0: // Media
      default:
        builder.setUsage(AudioAttributes.USAGE_MEDIA)
          .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC);
        break;
    }
    return builder.build();
  }

  private void registerNoisyReceiver() {
    final IntentFilter filter = new IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY);
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
      context.registerReceiver(noisyReceiver, filter, Context.RECEIVER_EXPORTED);
    } else {
      context.registerReceiver(noisyReceiver, filter);
    }
  }

  private static native void nativeOnFocusChange(long handle, int focusChange);

  private static native void nativeOnRouteChange(long handle, int reason, String routeName);
}
