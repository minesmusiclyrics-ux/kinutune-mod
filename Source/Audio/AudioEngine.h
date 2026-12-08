#pragma once

#include "../JuceHeader.h"
#include "../Models/Project.h"
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

/**
 * Audio engine for playback and synthesis.
 */
class AudioEngine : public juce::AudioSource, public juce::ChangeListener {
public:
  AudioEngine();
  ~AudioEngine() override;

  // AudioSource interface
  void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override;
  void releaseResources() override;
  void
  getNextAudioBlock(const juce::AudioSourceChannelInfo &bufferToFill) override;

  // ChangeListener
  void changeListenerCallback(juce::ChangeBroadcaster *source) override;

  // Playback control
  void setProject(Project *proj) { project = proj; }
  void loadWaveform(const juce::AudioBuffer<float> &buffer, int sampleRate,
                    bool preservePosition = false);

  void play();
  void pause();
  void stop();
  void seek(double timeSeconds);

  // Loop control (seconds)
  void setLoopRange(double startSeconds, double endSeconds);
  void setLoopEnabled(bool enabled);
  void clearLoopRange();
  bool isLoopEnabled() const { return loopEnabled.load(); }

  // Temporary audition source. It loops independently of the project
  // transport, so previewing a note never moves the timeline playhead.
  // seamless: crossfade the tail into the head (sustained tones). false:
  // repeat the whole buffer from its start (drag feedback); a new buffer
  // while one is playing continues at the same relative position.
  // songStartSeconds: where the auditioned segment sits in the song, so aux
  // tracks can follow it; negative keeps them silent during the audition.
  void beginAuditionLoop(const juce::AudioBuffer<float> &buffer,
                         int sampleRate, bool seamless = true,
                         double songStartSeconds = -1.0);
  void endAuditionLoop();
  bool isAuditioning() const { return auditionActive.load(); }
  bool isAuditionSeamless() const { return auditionSeamless.load(); }

  // An auxiliary ("backing") track mixed into the output in sync with the
  // transport: a backing track ("oke"), a harmony guide, a chorus, etc.
  // Owned by the engine and shared with the UI through shared_ptr. The UI
  // edits gain / enabled / offsetSeconds through the atomics while the audio
  // thread reads them; gainSmoothed is only ever touched by the audio thread.
  struct AuxTrack {
    int id = 0;
    juce::String name;
    juce::AudioBuffer<float> buffer;
    int sampleRate = 44100;
    std::atomic<float> gain{1.0f};
    std::atomic<bool> enabled{true};
    std::atomic<double> offsetSeconds{0.0};
    float gainSmoothed = 1.0f;
  };

  // Aux track management (message thread). addAuxTrack takes over the buffer
  // (kept at its native channel count and sample rate) and returns the new
  // track's id.
  int addAuxTrack(juce::AudioBuffer<float> &&buffer, int sampleRate,
                  const juce::String &name);
  void removeAuxTrack(int id);
  void clearAuxTracks();
  int getNumAuxTracks() const;
  std::shared_ptr<AuxTrack> getAuxTrack(int index) const;

  // A non-active vocal track's rendered (pitch-corrected) waveform, mixed
  // into the output in sync with the transport exactly like an aux track,
  // but with no offset: every vocal track shares the song's start. The
  // ACTIVE vocal track is not mirrored here; it plays through the main
  // waveform as before. Owned by the engine and shared with the owner
  // through shared_ptr so gain / enabled can be edited through the atomics
  // while the audio thread reads them; gainSmoothed is audio-thread only.
  struct VocalTrackSource {
    int id = 0;
    juce::String name;
    juce::AudioBuffer<float> buffer;
    int sampleRate = 44100;
    std::atomic<float> gain{1.0f};
    std::atomic<bool> enabled{true};
    float gainSmoothed = 1.0f;
  };

  // Vocal source management (message thread). addVocalTrackSource copies
  // the buffer (the source Project keeps owning its own waveform) and
  // returns the new source's id.
  int addVocalTrackSource(const juce::AudioBuffer<float> &buffer,
                          int sampleRate, const juce::String &name);
  void removeVocalTrackSource(int id);
  void clearVocalTrackSources();
  int getNumVocalTrackSources() const;
  std::shared_ptr<VocalTrackSource> getVocalTrackSource(int index) const;

  bool isPlaying() const { return playing; }
  double getPosition() const; // Returns position in seconds
  double getDuration() const;

  // Callbacks
  using PositionCallback = std::function<void(double)>;
  using FinishCallback = std::function<void()>;

  void setPositionCallback(PositionCallback callback) {
    std::atomic_store(&positionCallback,
                      std::make_shared<PositionCallback>(std::move(callback)));
  }
  void setFinishCallback(FinishCallback callback) {
    std::atomic_store(&finishCallback,
                      std::make_shared<FinishCallback>(std::move(callback)));
  }
  void clearCallbacks() {
    std::atomic_store(&positionCallback, std::shared_ptr<PositionCallback>{});
    std::atomic_store(&finishCallback, std::shared_ptr<FinishCallback>{});
  }

  // Audio device management
  juce::AudioDeviceManager &getDeviceManager() { return deviceManager; }
  /// Opens the output device. @p savedStateXml is the state previously
  /// captured with juce::AudioDeviceManager::createStateXml() (empty on first
  /// run); when @p followSystemDefault is set the restored state only supplies
  /// the device type and the output falls back to that type's current default
  /// device.
  void initializeAudio(const juce::String &savedStateXml = {},
                       bool followSystemDefault = true);
  void shutdownAudio();

  // Volume control (dB, -60 to +12)
  void setVolumeDb(float dB);
  float getVolumeDb() const;

private:
  struct PositionUpdateState {
    std::atomic<double> latestSeconds{0.0};
    std::atomic<bool> callbackPending{false};
  };

  juce::AudioDeviceManager deviceManager;
  juce::AudioSourcePlayer audioSourcePlayer;

  /// Publish a freshly rendered waveform for the audio thread to pick up.
  /// Called on the message thread; the swap itself happens in
  /// getNextAudioBlock() so playback is never gated on the copy.
  void publishWaveform(const juce::AudioBuffer<float> &buffer, int sampleRate);

  /// Audio-thread side of the handoff: installs pendingWaveform and blends the
  /// outgoing samples into it across kWaveformSwapFadeSamples at the playhead.
  void applyPendingWaveformSwap();

  Project *project = nullptr;
  juce::AudioBuffer<float> currentWaveform;
  int waveformSampleRate = 44100;
  juce::AudioBuffer<float> auditionWaveform;
  int auditionSampleRate = 44100;
  juce::AudioBuffer<float> previousAuditionWaveform;
  int previousAuditionSampleRate = 44100;

  std::atomic<int64_t> currentPosition{0}; // Position in waveform samples
  std::atomic<int64_t> auditionPosition{0};
  std::atomic<double> auditionReadPosition{0.0};
  std::atomic<double> previousAuditionReadPosition{0.0};
  std::atomic<int> auditionTransitionSamplesRemaining{0};
  std::atomic<int> auditionTransitionSamplesTotal{0};
  std::atomic<bool> playing{false};
  std::atomic<bool> auditionActive{false};
  std::atomic<bool> auditionSeamless{true};
  std::atomic<bool> shouldStop{false};

  std::shared_ptr<PositionCallback> positionCallback;
  std::shared_ptr<FinishCallback> finishCallback;

  std::shared_ptr<PositionUpdateState> positionUpdateState =
      std::make_shared<PositionUpdateState>();

  double currentSampleRate = 44100.0;

  // For sample rate conversion
  juce::LagrangeInterpolator interpolator;
  double playbackRatio = 1.0;      // waveformSampleRate / deviceSampleRate
  double fractionalPosition = 0.0; // Sub-sample position for interpolation

  // Thread safety for waveform updates
  juce::SpinLock waveformLock;

  // Deferred waveform handoff. An incremental resynthesis commit publishes the
  // new composite here instead of stopping playback and deep-copying under
  // waveformLock; the audio thread installs it between blocks and crossfades
  // the outgoing samples into it, so a render that lands mid-playback is
  // inaudible rather than a hard silence gap on both edges.
  static constexpr int kWaveformSwapFadeSamples = 512;

  juce::AudioBuffer<float> pendingWaveform;
  int pendingWaveformSampleRate = 44100;
  // Holds the outgoing buffer so its deallocation happens on the message
  // thread (in publishWaveform) rather than inside the audio callback.
  juce::AudioBuffer<float> retiredWaveform;
  juce::SpinLock pendingWaveformLock;
  std::atomic<bool> waveformSwapPending{false};

  // Volume control (linear gain, lock-free for audio thread)
  std::atomic<float> volumeGain{1.0f};

  // Loop range (in waveform samples)
  std::atomic<bool> loopEnabled{false};
  std::atomic<int64_t> loopStartSample{0};
  std::atomic<int64_t> loopEndSample{0};

  // Aux (backing) tracks. The list is swapped on the message thread under
  // auxTracksLock; the audio thread only takes a try-lock snapshot per block,
  // so a busy lock simply skips the aux mix for that block.
  std::vector<std::shared_ptr<AuxTrack>> auxTracks;
  mutable juce::SpinLock auxTracksLock;
  int nextAuxTrackId = 1;

  // Where the current audition segment sits in the song (seconds), or -1
  // when aux tracks should stay silent during the audition.
  std::atomic<double> auditionSongStartSeconds{-1.0};

  // Mixes the aux tracks into `output` for one block whose first sample is at
  // song time `startSeconds`. When loopActive, times wrap into
  // [loopStartSec, loopEndSec); otherwise aux falls silent at mainDurationSec.
  // fadeLoopWrap additionally eases the aux contribution around the loop seam
  // (used by the audition path, whose segment loops tightly). Audio thread
  // only; no-op when no aux tracks are loaded.
  void mixAuxTracks(juce::AudioBuffer<float> &output, int startSample,
                    int numSamples, double startSeconds, bool loopActive,
                    double loopStartSec, double loopEndSec,
                    double mainDurationSec, bool fadeLoopWrap = false);

  // Vocal track sources. Same list-swap discipline as the aux tracks.
  std::vector<std::shared_ptr<VocalTrackSource>> vocalTrackSources;
  mutable juce::SpinLock vocalTrackSourcesLock;
  int nextVocalTrackSourceId = 1;

  // Mixes the vocal track sources into `output`; same transport semantics
  // as mixAuxTracks with the offset fixed at zero.
  void mixVocalTracks(juce::AudioBuffer<float> &output, int startSample,
                      int numSamples, double startSeconds, bool loopActive,
                      double loopStartSec, double loopEndSec,
                      double mainDurationSec, bool fadeLoopWrap = false);

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioEngine)
};
