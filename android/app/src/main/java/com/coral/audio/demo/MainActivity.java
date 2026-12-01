package com.coral.audio.demo;

import android.app.Activity;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

public final class MainActivity extends Activity {
  static {
    System.loadLibrary("native-lib");
  }

  private TextView status;
  private TextView log;
  private Button playButton;
  private boolean playing;
  private final Handler handler = new Handler(Looper.getMainLooper());

  @Override
  protected void onCreate(Bundle savedInstanceState) {
    super.onCreate(savedInstanceState);
    buildInterface();
    nativeInit(this, getApplicationContext());
    appendLog("Android engine demo started.");

    if (getIntent().getBooleanExtra("auto_demo", false)) {
      runAutoDemo();
    }
  }

  @Override
  protected void onDestroy() {
    nativeShutdown();
    super.onDestroy();
  }

  /** Called from the native AudioSession listener on its control thread. */
  public void onSessionEvent(int event, String message) {
    runOnUiThread(() -> {
      appendLog(message);
      status.setText("Last event: " + message);
      if (message.startsWith("Playback started")) {
        playing = true;
        playButton.setText("Pause");
      } else if (message.startsWith("Playback paused")) {
        playing = false;
        playButton.setText("Play");
      }
    });
  }

  private void buildInterface() {
    final LinearLayout root = new LinearLayout(this);
    root.setOrientation(LinearLayout.VERTICAL);
    root.setPadding(32, 48, 32, 32);
    root.setBackgroundColor(Color.WHITE);

    final TextView title = new TextView(this);
    title.setText("CoralAudio AudioSession");
    title.setTextSize(22);
    title.setTypeface(Typeface.DEFAULT_BOLD);
    root.addView(title);

    status = new TextView(this);
    status.setText("Session: starting");
    status.setTextSize(13);
    status.setTypeface(Typeface.MONOSPACE);
    root.addView(status);

    playButton = addButton(root, "Play", this::onPlayPause);
    addButton(root, "Simulate interruption", () -> nativeSimulateInterruption(0));
    addButton(root, "Simulate duck", () -> nativeSimulateInterruption(1));
    addButton(root, "Simulate permanent loss", () -> nativeSimulateInterruption(2));
    addButton(root, "End interruption", this::onSimulateEnded);
    addButton(root, "Simulate route loss", this::onSimulateRouteLoss);
    addButton(root, "Simulate service reset", this::onSimulateReset);
    addButton(root, "Toggle session", this::onToggleSession);

    log = new TextView(this);
    log.setTextSize(11);
    log.setTypeface(Typeface.MONOSPACE);
    log.setTextColor(Color.DKGRAY);
    log.setPadding(0, 24, 0, 0);
    root.addView(log, new LinearLayout.LayoutParams(
      ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

    final ScrollView scroll = new ScrollView(this);
    scroll.addView(root);
    setContentView(scroll);
  }

  private Button addButton(LinearLayout parent, String label, Runnable action) {
    final Button button = new Button(this);
    button.setText(label);
    button.setAllCaps(false);
    button.setOnClickListener(view -> action.run());
    final LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
      ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    params.topMargin = 8;
    parent.addView(button, params);
    return button;
  }

  private void onPlayPause() {
    nativePlayPause();
  }

  private void onSimulateEnded() {
    nativeSimulateInterruptionEnded();
  }

  private void onSimulateRouteLoss() {
    nativeSimulateRouteLoss();
  }

  private void onSimulateReset() {
    nativeSimulateReset();
  }

  private void onToggleSession() {
    nativeToggleSession();
  }

  private void runAutoDemo() {
    appendLog("Auto demo: play -> interrupt -> resume -> route loss -> reset");
    handler.postDelayed(this::onPlayPause, 1000);
    handler.postDelayed(() -> nativeSimulateInterruption(0), 2500);
    handler.postDelayed(this::onSimulateEnded, 4000);
    handler.postDelayed(this::onSimulateRouteLoss, 5500);
    handler.postDelayed(this::onSimulateReset, 7000);
  }

  private void appendLog(String message) {
    log.append(message + "\n");
  }

  private native void nativeInit(MainActivity activity, Context context);

  private native void nativePlayPause();

  private native void nativeSimulateInterruption(int type);

  private native void nativeSimulateInterruptionEnded();

  private native void nativeSimulateRouteLoss();

  private native void nativeSimulateReset();

  private native void nativeToggleSession();

  private native void nativeShutdown();
}
