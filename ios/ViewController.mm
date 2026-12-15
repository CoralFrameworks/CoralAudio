#import "ViewController.h"

#include <coral/audio/AudioBuffer.h>
#include <coral/audio/AudioEngine.h>
#include <coral/audio/AudioFormat.h>
#include <coral/audio/AudioMixerNode.h>
#include <coral/audio/AudioPlaybackCoordinator.h>
#include <coral/audio/AudioPlayerNode.h>
#include <coral/audio/AudioSession.h>

#include <cmath>
#include <memory>
#include <string>

using namespace coral;

namespace {

NSString* routeName(const AudioRoute& route) {
  if (route.name.empty()) {
    return @"(unknown)";
  }
  return [NSString stringWithUTF8String:route.name.c_str()];
}

NSString* interruptionName(const AudioInterruptionType type) {
  switch (type) {
    case AudioInterruptionType::Transient:
      return @"transient";
    case AudioInterruptionType::TransientCanDuck:
      return @"transient-can-duck";
    case AudioInterruptionType::Permanent:
      return @"permanent";
  }
  return @"unknown";
}

/** One second of a 480 Hz sine, looping, in the CoralAudio graph format. */
std::unique_ptr<AudioPCMBuffer> makeToneBuffer() {
  const auto format = AudioFormat::InitStandardFormatWithSampleRate(48000.0, 2);
  if (!format.has_value()) {
    return nullptr;
  }
  constexpr AudioFrameCount kFrames = 48000;
  auto buffer = AudioPCMBuffer::InitWithPCMFormat(format.value(), kFrames);
  if (!buffer) {
    return nullptr;
  }
  buffer->setFrameLength(kFrames);
  float** channels = buffer->floatChannelData();
  if (channels == nullptr) {
    return nullptr;
  }
  const double frequency = 480.0;
  const double amplitude = 0.12;
  for (uint32_t channel = 0; channel < 2; ++channel) {
    for (AudioFrameCount frame = 0; frame < kFrames; ++frame) {
      const double phase = 2.0 * std::acos(-1.0) * frequency * static_cast<double>(frame) / 48000.0;
      channels[channel][frame] = static_cast<float>(amplitude * std::sin(phase));
    }
  }
  return buffer;
}

} // namespace anonymous

@interface ViewController ()
- (void)handleInterruptionBegan:(NSInteger)type;
- (void)handleInterruptionEnded:(BOOL)shouldResume;
- (void)handleRouteChanged:(NSInteger)reason previous:(NSString*)previous current:(NSString*)current;
- (void)handleSessionDisconnected;
- (void)handleMediaServicesReset;
- (void)handleSessionStateChangedFrom:(NSInteger)oldState to:(NSInteger)newState;
- (void)handleCoordinatorStateChangedFrom:(NSInteger)oldState to:(NSInteger)newState;
- (void)handleCoordinatorError:(NSString*)message;
@end

/**
 * Forwards the C++ AudioSession events to the view controller on the main queue. The session
 * delivers its callbacks on its own control thread.
 */
class DemoSessionListener final : public AudioSessionListener {
  public:
  explicit DemoSessionListener(ViewController* owner)
          : mOwner(owner) {}

  void onInterruptionBegan(const AudioInterruptionType type) override {
    ViewController* owner = mOwner;
    const NSInteger rawType = static_cast<NSInteger>(type);
    dispatch_async(dispatch_get_main_queue(), ^{
      [owner handleInterruptionBegan:rawType];
    });
  }

  void onInterruptionEnded(const bool shouldResume) override {
    ViewController* owner = mOwner;
    dispatch_async(dispatch_get_main_queue(), ^{
      [owner handleInterruptionEnded:shouldResume];
    });
  }

  void onRouteChanged(const AudioRouteChangeReason reason, const AudioRoute& previousRoute,
          const AudioRoute& currentRoute) override {
    ViewController* owner = mOwner;
    NSString* previous = routeName(previousRoute);
    NSString* current = routeName(currentRoute);
    const NSInteger rawReason = static_cast<NSInteger>(reason);
    dispatch_async(dispatch_get_main_queue(), ^{
      [owner handleRouteChanged:rawReason previous:previous current:current];
    });
  }

  void onSessionDisconnected() override {
    ViewController* owner = mOwner;
    dispatch_async(dispatch_get_main_queue(), ^{
      [owner handleSessionDisconnected];
    });
  }

  void onMediaServicesReset() override {
    ViewController* owner = mOwner;
    dispatch_async(dispatch_get_main_queue(), ^{
      [owner handleMediaServicesReset];
    });
  }

  void onSessionStateChanged(const AudioSessionState oldState, const AudioSessionState newState) override {
    ViewController* owner = mOwner;
    const NSInteger from = static_cast<NSInteger>(oldState);
    const NSInteger to = static_cast<NSInteger>(newState);
    dispatch_async(dispatch_get_main_queue(), ^{
      [owner handleSessionStateChangedFrom:from to:to];
    });
  }

  private:
  __unsafe_unretained ViewController* mOwner;
};

/**
 * Forwards the playback coordinator state to the view controller. The coordinator applies the
 * session policy, so the controller only displays it.
 */
class DemoCoordinatorListener final : public AudioPlaybackCoordinator::Listener {
  public:
  explicit DemoCoordinatorListener(ViewController* owner)
          : mOwner(owner) {}

  void onCoordinatorStateChanged(const AudioPlaybackCoordinator::State oldState,
          const AudioPlaybackCoordinator::State newState) override {
    ViewController* owner = mOwner;
    const NSInteger from = static_cast<NSInteger>(oldState);
    const NSInteger to = static_cast<NSInteger>(newState);
    dispatch_async(dispatch_get_main_queue(), ^{
      [owner handleCoordinatorStateChangedFrom:from to:to];
    });
  }

  void onCoordinatorError(const Error& error) override {
    ViewController* owner = mOwner;
    NSString* message = [NSString stringWithUTF8String:error.failureReason.c_str()];
    dispatch_async(dispatch_get_main_queue(), ^{
      [owner handleCoordinatorError:message];
    });
  }

  private:
  __unsafe_unretained ViewController* mOwner;
};

@implementation ViewController {
  std::shared_ptr<AudioSession> _session;
  std::shared_ptr<DemoSessionListener> _listener;

  std::shared_ptr<AudioEngine> _engine;
  std::shared_ptr<AudioPlayerNode> _player;
  std::shared_ptr<AudioMixerNode> _mixer;
  std::shared_ptr<AudioPlaybackCoordinator> _coordinator;
  std::shared_ptr<DemoCoordinatorListener> _coordinatorListener;

  UILabel* _statusLabel;
  UIButton* _playButton;
  UITextView* _logView;

  BOOL _autoDemoStarted;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.title = @"CoralAudio AudioSession";
  self.view.backgroundColor = [UIColor systemBackgroundColor];

  [self buildInterface];
  [self setupAudio];
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];

  if (!_autoDemoStarted && [[[NSProcessInfo processInfo] arguments] containsObject:@"--auto-demo"]) {
    _autoDemoStarted = YES;
    [self runAutoDemo];
  }
}

- (void)runAutoDemo {
  [self appendSessionLog:@"Auto demo: play -> interrupt -> resume -> route loss -> reset\n"];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    [self onPlayPause];
  });
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (1.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    [self onSimulateInterruption];
  });
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (2.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    [self onSimulateInterruptionEnded];
  });
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (3.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    [self onSimulateRouteChange];
  });
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t) (4.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    [self onSimulateReset];
  });
}

- (void)dealloc {
  _coordinator.reset();
  _coordinatorListener.reset();
  if (_session && _listener) {
    _session->removeListener(_listener);
  }
  if (_session) {
    _session->deactivate();
  }
  if (_engine) {
    _engine->stop();
  }
  if (_player) {
    _player->stop();
  }
}

// ==================================================================================================
//  UI
// ==================================================================================================

- (UIButton*)buttonWithTitle:(NSString*)title action:(SEL)action {
  UIButton* button = [UIButton buttonWithType:UIButtonTypeSystem];
  [button setTitle:title forState:UIControlStateNormal];
  button.titleLabel.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
  button.contentEdgeInsets = UIEdgeInsetsMake(10.0, 12.0, 10.0, 12.0);
  button.layer.cornerRadius = 8.0;
  button.backgroundColor = [UIColor secondarySystemBackgroundColor];
  [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return button;
}

- (void)buildInterface {
  UILabel* title = [[UILabel alloc] init];
  title.text = @"AudioSession";
  title.font = [UIFont preferredFontForTextStyle:UIFontTextStyleTitle2];

  _statusLabel = [[UILabel alloc] init];
  _statusLabel.text = @"Session: inactive";
  _statusLabel.font = [UIFont monospacedSystemFontOfSize:13.0 weight:UIFontWeightMedium];
  _statusLabel.numberOfLines = 0;

  _playButton = [self buttonWithTitle:@"Play" action:@selector(onPlayPause)];
  UIButton* interrupt = [self buttonWithTitle:@"Simulate interruption" action:@selector(onSimulateInterruption)];
  UIButton* duck = [self buttonWithTitle:@"Simulate duck" action:@selector(onSimulateDuck)];
  UIButton* endInterruption = [self buttonWithTitle:@"End interruption" action:@selector(onSimulateInterruptionEnded)];
  UIButton* route = [self buttonWithTitle:@"Simulate route loss" action:@selector(onSimulateRouteChange)];
  UIButton* reset = [self buttonWithTitle:@"Simulate service reset" action:@selector(onSimulateReset)];
  UIButton* deactivate = [self buttonWithTitle:@"Deactivate session" action:@selector(onDeactivate)];

  UIStackView* buttons = [[UIStackView alloc]
          initWithArrangedSubviews:@[_playButton, interrupt, duck, endInterruption, route, reset, deactivate]];
  buttons.axis = UILayoutConstraintAxisVertical;
  buttons.spacing = 8.0;

  _logView = [[UITextView alloc] init];
  _logView.editable = NO;
  _logView.selectable = YES;
  _logView.alwaysBounceVertical = YES;
  _logView.font = [UIFont monospacedSystemFontOfSize:12.0 weight:UIFontWeightRegular];
  _logView.backgroundColor = [UIColor secondarySystemBackgroundColor];
  _logView.layer.cornerRadius = 8.0;
  _logView.textContainerInset = UIEdgeInsetsMake(8.0, 8.0, 8.0, 8.0);

  UIStackView* header = [[UIStackView alloc] initWithArrangedSubviews:@[title, _statusLabel]];
  header.axis = UILayoutConstraintAxisVertical;
  header.spacing = 4.0;

  UIStackView* stack = [[UIStackView alloc] initWithArrangedSubviews:@[header, buttons]];
  stack.axis = UILayoutConstraintAxisVertical;
  stack.spacing = 16.0;
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  _logView.translatesAutoresizingMaskIntoConstraints = NO;

  [self.view addSubview:stack];
  [self.view addSubview:_logView];

  UILayoutGuide* guide = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [stack.topAnchor constraintEqualToAnchor:guide.topAnchor constant:16.0],
    [stack.leadingAnchor constraintEqualToAnchor:guide.leadingAnchor constant:16.0],
    [stack.trailingAnchor constraintEqualToAnchor:guide.trailingAnchor constant:-16.0],

    [_logView.topAnchor constraintEqualToAnchor:stack.bottomAnchor constant:16.0],
    [_logView.leadingAnchor constraintEqualToAnchor:guide.leadingAnchor constant:16.0],
    [_logView.trailingAnchor constraintEqualToAnchor:guide.trailingAnchor constant:-16.0],
    [_logView.bottomAnchor constraintEqualToAnchor:guide.bottomAnchor constant:-16.0],
    [_logView.heightAnchor constraintGreaterThanOrEqualToConstant:160.0],
  ]];

  [self appendSessionLog:@"iOS simulator demo. Use the buttons to inject the events.\n"];
  [self updateStatus];
}

- (void)appendSessionLog:(NSString*)text {
  if (![NSThread isMainThread]) {
    dispatch_async(dispatch_get_main_queue(), ^{
      [self appendSessionLog:text];
    });
    return;
  }
  NSLog(@"[CoralAudioDemo] %@", text);
  if (_logView.text.length == 0) {
    _logView.text = text;
  } else {
    _logView.text = [_logView.text stringByAppendingString:text];
  }
  const NSRange end = NSMakeRange(_logView.text.length, 0);
  [_logView scrollRangeToVisible:end];
}

- (void)updateStatus {
  NSString* state = @"inactive";
  if (_session) {
    switch (_session->state()) {
      case AudioSessionState::Active:
        state = @"active";
        break;
      case AudioSessionState::Interrupted:
        state = @"interrupted";
        break;
      case AudioSessionState::Inactive:
      default:
        state = @"inactive";
        break;
    }
  }
  const BOOL running = _engine != nullptr && _engine->isRunning();
  const float volume = _mixer != nullptr ? _mixer->getOutputVolume() : 0.0f;
  const BOOL playing = _coordinator != nullptr && _coordinator->isPlaying();
  _statusLabel.text = [NSString stringWithFormat:@"Session: %@ | engine: %@ | volume: %.1f", state,
          (running ? @"running" : @"stopped"), volume];
  [_playButton setTitle:(playing ? @"Pause" : @"Play") forState:UIControlStateNormal];
}

// ==================================================================================================
//  Audio
// ==================================================================================================

- (void)setupAudio {
  _session = AudioSession::Create();
  _listener = std::make_shared<DemoSessionListener>(self);
  _session->addListener(_listener);

  AudioSessionConfiguration configuration;
  configuration.usage = AudioUsage::Media;
  configuration.mixWithOthers = false;
  configuration.duckOthers = false;

  Error* error = nullptr;
  if (!_session->configure(configuration, &error)) {
    [self appendSessionLog:[NSString stringWithFormat:@"configure failed: %s\n",
                                   error != nullptr ? error->failureReason.c_str() : "unknown"]];
    delete error;
    return;
  }
  delete error;
  error = nullptr;

  _engine = AudioEngine::Create();
  _player = std::make_shared<AudioPlayerNode>();
  _engine->attachNode(_player);
  _mixer = _engine->mainMixerNode();

  const auto format = AudioFormat::InitStandardFormatWithSampleRate(48000.0, 2);
  if (format.has_value()) {
    _engine->connect(_player, _mixer, format);
  }
  auto tone = makeToneBuffer();
  if (!tone) {
    [self appendSessionLog:@"Could not create the tone buffer.\n"];
    return;
  }
  _player->scheduleBuffer(std::move(tone), std::nullopt, AudioPlayerNode::BufferOptions::kBufferLoops,
          AudioPlayerNode::CompletionHandler{});
  _engine->prepare();
  _coordinator = AudioPlaybackCoordinator::Create(_session, _engine, _mixer, _player);
  if (_coordinator) {
    _coordinatorListener = std::make_shared<DemoCoordinatorListener>(self);
    _coordinator->addListener(_coordinatorListener);
    [self appendSessionLog:@"CoralAudio engine prepared: 480 Hz looping tone, RemoteIO output.\n"];
  } else {
    [self appendSessionLog:@"Could not create the AudioPlaybackCoordinator.\n"];
  }
  [self updateStatus];
}

- (void)startPlayback {
  if (!_coordinator) {
    return;
  }
  Error* error = nullptr;
  if (!_coordinator->play(&error)) {
    [self appendSessionLog:[NSString stringWithFormat:@"Playback start failed: %s\n",
                                   error != nullptr ? error->failureReason.c_str() : "unknown"]];
    delete error;
    return;
  }
  delete error;
  [self appendSessionLog:@"Playback started.\n"];
  [self updateStatus];
}

- (void)pausePlayback {
  if (_coordinator) {
    _coordinator->pause();
  }
  [self updateStatus];
}

// ==================================================================================================
//  Actions
// ==================================================================================================

- (void)onPlayPause {
  if (_coordinator && _coordinator->isPlaying()) {
    [self pausePlayback];
  } else {
    [self startPlayback];
  }
}

- (void)onSimulateInterruption {
  [self appendSessionLog:@"Inject: transient interruption\n"];
  _session->simulateInterruption(AudioInterruptionType::Transient, true);
}

- (void)onSimulateDuck {
  [self appendSessionLog:@"Inject: transient-can-duck\n"];
  _session->simulateInterruption(AudioInterruptionType::TransientCanDuck, true);
}

- (void)onSimulateInterruptionEnded {
  [self appendSessionLog:@"Inject: interruption ended (should resume)\n"];
  _session->simulateInterruptionEnded(true);
}

- (void)onSimulateRouteChange {
  [self appendSessionLog:@"Inject: old output device unavailable\n"];
  AudioRoute previous;
  previous.name = "Headphones";
  previous.isHeadphones = true;
  AudioRoute current;
  current.name = "Speaker";
  _session->simulateRouteChange(AudioRouteChangeReason::OldDeviceUnavailable, previous, current);
}

- (void)onSimulateReset {
  [self appendSessionLog:@"Inject: media services reset\n"];
  _session->simulateMediaServicesReset();
}

- (void)onDeactivate {
  if (_session->state() == AudioSessionState::Active) {
    [self pausePlayback];
    _session->deactivate();
    [self appendSessionLog:@"Session deactivated.\n"];
  } else {
    Error* error = nullptr;
    if (!_session->activate(&error)) {
      [self appendSessionLog:[NSString stringWithFormat:@"activate failed: %s\n",
                                     error != nullptr ? error->failureReason.c_str() : "unknown"]];
    } else {
      [self appendSessionLog:@"Session activated.\n"];
    }
    delete error;
  }
  [self updateStatus];
}

// ==================================================================================================
//  AudioSession events
// ==================================================================================================

- (void)handleInterruptionBegan:(NSInteger)type {
  const auto interruption = static_cast<AudioInterruptionType>(type);
  [self appendSessionLog:[NSString
                                 stringWithFormat:@"Event: interruption began (%@)\n", interruptionName(interruption)]];
  [self updateStatus];
}

- (void)handleInterruptionEnded:(BOOL)shouldResume {
  [self appendSessionLog:[NSString stringWithFormat:@"Event: interruption ended (shouldResume=%d)\n",
                                 shouldResume ? 1 : 0]];
  [self updateStatus];
}

- (void)handleRouteChanged:(NSInteger)reason previous:(NSString*)previous current:(NSString*)current {
  [self appendSessionLog:[NSString stringWithFormat:@"Event: route change %ld: %@ -> %@\n", (long) reason, previous,
                                 current]];
  [self updateStatus];
}

- (void)handleSessionDisconnected {
  [self appendSessionLog:@"Event: session disconnected\n"];
  [self updateStatus];
}

- (void)handleMediaServicesReset {
  [self appendSessionLog:@"Event: media services reset. Rebuild the audio objects.\n"];
  [self updateStatus];
}

- (void)handleCoordinatorStateChangedFrom:(NSInteger)oldState to:(NSInteger)newState {
  [self appendSessionLog:[NSString stringWithFormat:@"Coordinator state: %ld -> %ld\n", (long) oldState,
                                 (long) newState]];
  [self updateStatus];
}

- (void)handleCoordinatorError:(NSString*)message {
  [self appendSessionLog:[NSString stringWithFormat:@"Coordinator error: %@\n", message]];
  [self updateStatus];
}

- (void)handleSessionStateChangedFrom:(NSInteger)oldState to:(NSInteger)newState {
  [self appendSessionLog:[NSString stringWithFormat:@"Event: state %ld -> %ld\n", (long) oldState, (long) newState]];
  [self updateStatus];
}

@end
