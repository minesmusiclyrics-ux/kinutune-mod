#include "AudioEngine.h"
#include "../Utils/AppLogger.h"
#include <algorithm>

AudioEngine::AudioEngine() {}

AudioEngine::~AudioEngine() { shutdownAudio(); }

namespace {
// Name of the current device type's default output, or empty if it has none.
juce::String defaultOutputDeviceName(juce::AudioDeviceManager &manager) {
  auto *type = manager.getCurrentDeviceTypeObject();
  if (type == nullptr)
    return {};

  auto devices = type->getDeviceNames(false);
  const int defaultIndex = type->getDefaultDeviceIndex(false);
  if (juce::isPositiveAndBelow(defaultIndex, devices.size()))
    return devices[defaultIndex];

  return devices.size() > 0 ? devices[0] : juce::String();
}
} // namespace

void AudioEngine::initializeAudio(const juce::String &savedStateXml,
                                  bool followSystemDefault) {
  // Initialize audio device, restoring the device type / device / sample rate
  // / buffer size the user last chose. Passing the state to initialise() (0 in,
  // stereo out) falls back to the default device if the saved one is gone.
  std::unique_ptr<juce::XmlElement> savedState;
  if (savedStateXml.isNotEmpty())
    savedState = juce::parseXML(savedStateXml);

  for (auto *type : deviceManager.getAvailableDeviceTypes())
    LOG("AudioEngine: driver '" + type->getTypeName() + "' outputs: " +
        type->getDeviceNames(false).joinIntoString(", "));

  if (savedState != nullptr)
    deviceManager.initialise(0, 2, savedState.get(), true);
  else
    deviceManager.initialiseWithDefaultDevices(0, 2);

  // "System Default" stores the driver but no device name, and JUCE opens
  // nothing for an empty name. Resolve it against the restored driver so the
  // output tracks that driver's current default device. This has to run before
  // the fallback below, or a perfectly usable driver looks dead.
  if (followSystemDefault && savedState != nullptr) {
    const auto targetName = defaultOutputDeviceName(deviceManager);
    auto *current = deviceManager.getCurrentAudioDevice();
    if (targetName.isNotEmpty() &&
        (current == nullptr || current->getName() != targetName)) {
      auto setup = deviceManager.getAudioDeviceSetup();
      setup.outputDeviceName = targetName;
      setup.sampleRate = 0.0;
      setup.bufferSize = 0;
      setup.useDefaultOutputChannels = true;
      setup.outputChannels.clear();
      deviceManager.setAudioDeviceSetup(setup, true);
    }
  }

  // Nothing opened, so the saved driver really is unusable (e.g. JACK with no
  // jackd running). JUCE's own fallback retries the default device of that
  // same dead driver, so drop to the first available one explicitly.
  if (deviceManager.getCurrentAudioDevice() == nullptr) {
    if (auto *firstType = deviceManager.getAvailableDeviceTypes().getFirst())
      deviceManager.setCurrentAudioDeviceType(firstType->getTypeName(), false);
    deviceManager.initialiseWithDefaultDevices(0, 2);
  }

  if (auto *device = deviceManager.getCurrentAudioDevice())
    LOG("AudioEngine: output device '" + device->getName() + "' (driver " +
        device->getTypeName() + ", " +
        juce::String(device->getCurrentSampleRate(), 0) + " Hz, " +
        juce::String(device->getCurrentBufferSizeSamples()) + " samples)");
  else
    LOG("AudioEngine: no output device could be opened");

  deviceManager.addAudioCallback(&audioSourcePlayer);
  audioSourcePlayer.setSource(this);
}

void AudioEngine::shutdownAudio() {
  audioSourcePlayer.setSource(nullptr);
  deviceManager.removeAudioCallback(&audioSourcePlayer);
  deviceManager.closeAudioDevice();
}

void AudioEngine::prepareToPlay(int samplesPerBlockExpected,
                                double sampleRate) {
  currentSampleRate = sampleRate;
  playbackRatio = static_cast<double>(waveformSampleRate) / sampleRate;
  interpolator.reset();
  fractionalPosition = 0.0;

}

void AudioEngine::releaseResources() {}

void AudioEngine::getNextAudioBlock(
    const juce::AudioSourceChannelInfo &bufferToFill) {
  // Install any waveform published since the last block. This runs before the
  // !playing early-out so a swap published while paused still lands promptly.
  if (waveformSwapPending.load(std::memory_order_acquire))
    applyPendingWaveformSwap();

  const bool auditioning = auditionActive.load();
  if (!playing ||
      (auditioning ? auditionWaveform.getNumSamples()
                   : currentWaveform.getNumSamples()) == 0) {
    bufferToFill.clearActiveBufferRegion();
    return;
  }

  const juce::SpinLock::ScopedTryLockType lock(waveformLock);
  if (!lock.isLocked()) {
    // Waveform is being updated, output silence to avoid glitches
    bufferToFill.clearActiveBufferRegion();
    return;
  }

  // Audition is a self-contained loop: crossfade its tail into its head and
  // then continue after the already-crossfaded head section. This eliminates
  // the click/gap of a hard wrap without affecting the project transport.
  if (auditioning) {
    auto *outputBuffer = bufferToFill.buffer;
    const int numOutputSamples = bufferToFill.numSamples;
    const int startSample = bufferToFill.startSample;
    const bool seamless = auditionSeamless.load();
    auto renderLoopSample = [this, seamless](const juce::AudioBuffer<float> &waveform,
                                             int sampleRate, double &position) {
      const int sampleCount = waveform.getNumSamples();
      const int overlap = seamless ? std::min(8192, std::max(1, sampleCount / 2)) : 0;
      const double overlapStart = static_cast<double>(sampleCount - overlap);
      const double sampleRatio = currentSampleRate > 0.0
                                     ? static_cast<double>(sampleRate) / currentSampleRate
                                     : 1.0;
      auto sampleAt = [&waveform, sampleCount](double samplePosition) {
        samplePosition = juce::jlimit(0.0,
                                      static_cast<double>(sampleCount - 1),
                                      samplePosition);
        const int left = static_cast<int>(samplePosition);
        const int right = std::min(sampleCount - 1, left + 1);
        const float fraction = static_cast<float>(samplePosition - left);
        const auto *data = waveform.getReadPointer(0);
        return data[left] + fraction * (data[right] - data[left]);
      };

      float value = sampleAt(position);
      if (overlap > 0 && position >= overlapStart) {
        const float t = static_cast<float>((position - overlapStart) / overlap);
        value = value * std::cos(t * juce::MathConstants<float>::halfPi) +
                sampleAt(position - overlapStart) *
                    std::sin(t * juce::MathConstants<float>::halfPi);
      }
      position += sampleRatio;
      while (position >= sampleCount)
        position -= static_cast<double>(sampleCount - overlap);
      return value;
    };

    outputBuffer->clear(startSample, numOutputSamples);
    auto *output = outputBuffer->getWritePointer(0, startSample);
    double position = auditionReadPosition.load();
    const double auditionBlockStartPos = position;
    double previousPosition = previousAuditionReadPosition.load();
    int transitionRemaining = auditionTransitionSamplesRemaining.load();
    const int transitionTotal = auditionTransitionSamplesTotal.load();
    for (int i = 0; i < numOutputSamples; ++i) {
      float value = renderLoopSample(auditionWaveform, auditionSampleRate,
                                     position);
      if (transitionRemaining > 0 && transitionTotal > 0 &&
          previousAuditionWaveform.getNumSamples() > 0) {
        const float t = 1.0f - static_cast<float>(transitionRemaining) /
                                    static_cast<float>(transitionTotal);
        const float oldValue = renderLoopSample(previousAuditionWaveform,
                                                previousAuditionSampleRate,
                                                previousPosition);
        value = oldValue * std::cos(t * juce::MathConstants<float>::halfPi) +
                value * std::sin(t * juce::MathConstants<float>::halfPi);
        --transitionRemaining;
      }
      output[i] = value;
    }

    const float gain = volumeGain.load();
    if (std::abs(gain - 1.0f) > 0.0001f)
      juce::FloatVectorOperations::multiply(output, gain, numOutputSamples);
    for (int ch = 1; ch < outputBuffer->getNumChannels(); ++ch)
      outputBuffer->copyFrom(ch, startSample, output, numOutputSamples);
    auditionReadPosition.store(position);
    previousAuditionReadPosition.store(previousPosition);
    auditionTransitionSamplesRemaining.store(transitionRemaining);

    // Aux (backing) tracks follow the segment's place in the song while it
    // loops, so a dragged note can be judged against the backing. The aux
    // time base advances with the device clock and wraps with the segment.
    const double songStart = auditionSongStartSeconds.load();
    if (songStart >= 0.0 && auditionSampleRate > 0) {
      const double segmentSeconds =
          static_cast<double>(auditionWaveform.getNumSamples()) /
          auditionSampleRate;
      if (segmentSeconds > 0.0)
        mixAuxTracks(*outputBuffer, startSample, numOutputSamples,
                     songStart + auditionBlockStartPos / auditionSampleRate,
                     /*loopActive*/ true, songStart, songStart + segmentSeconds,
                     songStart + segmentSeconds, /*fadeLoopWrap*/ true);
        // The other vocal tracks follow the audition too, so a dragged note
        // can be judged against the harmony it belongs with.
        mixVocalTracks(*outputBuffer, startSample, numOutputSamples,
                       songStart + auditionBlockStartPos / auditionSampleRate,
                       /*loopActive*/ true, songStart,
                       songStart + segmentSeconds, songStart + segmentSeconds,
                       /*fadeLoopWrap*/ true);
    }
    return;
  }

  auto *outputBuffer = bufferToFill.buffer;
  auto numOutputSamples = bufferToFill.numSamples;
  auto startSample = bufferToFill.startSample;

  int64_t pos = auditioning ? auditionPosition.load() : currentPosition.load();
  const auto &activeWaveform = auditioning ? auditionWaveform : currentWaveform;
  const int activeSampleRate = auditioning ? auditionSampleRate : waveformSampleRate;
  const double activePlaybackRatio =
      currentSampleRate > 0.0 ? static_cast<double>(activeSampleRate) / currentSampleRate
                              : 1.0;
  int64_t waveformLength = activeWaveform.getNumSamples();

  bool loopActive = auditioning || loopEnabled.load();
  int64_t loopStart = auditioning ? 0 : loopStartSample.load();
  int64_t loopEnd = auditioning ? waveformLength : loopEndSample.load();

  if (loopActive) {
    loopStart = juce::jlimit<int64_t>(0, waveformLength, loopStart);
    loopEnd = juce::jlimit<int64_t>(0, waveformLength, loopEnd);
    if (loopEnd <= loopStart)
      loopActive = false;
  }

  if (!loopActive && pos >= waveformLength) {
    bufferToFill.clearActiveBufferRegion();
    playing = false;
    currentPosition.store(0);
    interpolator.reset();

    // Schedule callback on message thread
    if (auto cb = std::atomic_load(&finishCallback))
      juce::MessageManager::callAsync([cb]() { (*cb)(); });
    return;
  }

  if (loopActive && pos >= loopEnd) {
    pos = loopStart;
    interpolator.reset();
  }

  // Song position of the first sample this block renders; the aux tracks are
  // mixed against it after the waveform has been rendered.
  const int64_t blockStartPos = pos;

  // Use interpolator for sample rate conversion
  const float *inputData = activeWaveform.getReadPointer(0);
  float *outputData = outputBuffer->getWritePointer(0, startSample);

  outputBuffer->clear(startSample, numOutputSamples);

  int samplesRemaining = numOutputSamples;
  int writeOffset = 0;

  while (samplesRemaining > 0) {
    int64_t segmentEnd = loopActive ? loopEnd : waveformLength;
    int64_t inputAvailable = segmentEnd - pos;

    if (inputAvailable <= 0) {
      if (loopActive) {
        pos = loopStart;
        interpolator.reset();
        continue;
      }
      break;
    }

    int maxOutput = static_cast<int>(inputAvailable / activePlaybackRatio);
    if (maxOutput <= 0) {
      if (loopActive) {
        pos = loopStart;
        interpolator.reset();
        continue;
      }
      break;
    }

    int outCount = std::min(samplesRemaining, maxOutput);
    int samplesUsed = interpolator.process(activePlaybackRatio, inputData + pos,
                                           outputData + writeOffset, outCount,
                                           static_cast<int>(inputAvailable),
                                           0 // No wrap
    );

    pos += samplesUsed;
    samplesRemaining -= outCount;
    writeOffset += outCount;

    if (loopActive && pos >= loopEnd) {
      pos = loopStart;
      interpolator.reset();
    }
  }

  // Apply volume gain (lock-free read)
  float gain = volumeGain.load();
  if (std::abs(gain - 1.0f) > 0.0001f) // Only apply if not unity gain
  {
    juce::FloatVectorOperations::multiply(outputData, gain, numOutputSamples);
  }

  if (auditioning)
    auditionPosition.store(pos);
  else
    currentPosition.store(pos);

  // Copy to other channels (if stereo output)
  for (int ch = 1; ch < outputBuffer->getNumChannels(); ++ch) {
    outputBuffer->copyFrom(ch, startSample,
                           outputBuffer->getReadPointer(0, startSample),
                           numOutputSamples);
  }

  // Aux (backing) tracks ride the same transport: same start position, same
  // loop range, silent past the end of the song when not looping.
  mixAuxTracks(*outputBuffer, startSample, numOutputSamples,
               static_cast<double>(blockStartPos) / activeSampleRate,
               loopActive, static_cast<double>(loopStart) / activeSampleRate,
               static_cast<double>(loopEnd) / activeSampleRate,
               static_cast<double>(waveformLength) / activeSampleRate);

  // The non-active vocal tracks ride the same transport too: the listener
  // hears the whole vocal arrangement, while only the active track's notes
  // can be edited.
  mixVocalTracks(*outputBuffer, startSample, numOutputSamples,
                 static_cast<double>(blockStartPos) / activeSampleRate,
                 loopActive, static_cast<double>(loopStart) / activeSampleRate,
                 static_cast<double>(loopEnd) / activeSampleRate,
                 static_cast<double>(waveformLength) / activeSampleRate);

  if (!loopActive && samplesRemaining > 0) {
    playing = false;
    currentPosition.store(0);
    interpolator.reset();
    if (auto cb = std::atomic_load(&finishCallback))
      juce::MessageManager::callAsync([cb]() { (*cb)(); });
  }

  // Update position callback
  if (!auditioning)
    if (auto cb = std::atomic_load(&positionCallback)) {
    auto state = positionUpdateState;
    state->latestSeconds.store(static_cast<double>(currentPosition.load()) /
                               waveformSampleRate);

    // Schedule at most one pending callback to avoid flooding the message
    // thread
    if (!state->callbackPending.exchange(true)) {
      juce::MessageManager::callAsync([cb, state]() {
        state->callbackPending.store(false);
        (*cb)(state->latestSeconds.load());
      });
    }
    }
}

void AudioEngine::mixAuxTracks(juce::AudioBuffer<float> &output, int startSample,
                               int numSamples, double startSeconds,
                               bool loopActive, double loopStartSec,
                               double loopEndSec, double mainDurationSec,
                               bool fadeLoopWrap) {
  // Snapshot the track list once per block. If the message thread holds the
  // lock (a track is being added or removed), skip the aux mix for this
  // block instead of stalling the audio thread.
  std::vector<std::shared_ptr<AuxTrack>> tracks;
  {
    const juce::SpinLock::ScopedTryLockType lock(auxTracksLock);
    if (!lock.isLocked() || auxTracks.empty())
      return;
    tracks = auxTracks;
  }

  if (currentSampleRate <= 0.0 || numSamples <= 0)
    return;

  const int numChannels = output.getNumChannels();
  const double loopLength = loopEndSec - loopStartSec;
  const bool loopUsable = loopActive && loopLength > 0.0;
  constexpr double kWrapFadeSeconds = 0.005;

  for (auto &track : tracks) {
    if (track == nullptr)
      continue;

    const int trackSamples = track->buffer.getNumSamples();
    const int trackChannels = track->buffer.getNumChannels();
    if (trackSamples <= 0 || trackChannels <= 0 || track->sampleRate <= 0)
      continue;

    const double trackDuration =
        static_cast<double>(trackSamples) / track->sampleRate;
    const float targetGain = track->enabled.load() ? track->gain.load() : 0.0f;
    float smoothed = track->gainSmoothed;
    if (smoothed <= 0.0001f && targetGain <= 0.0f)
      continue; // Fully muted and settled: nothing to render.

    const double offset = track->offsetSeconds.load();

    for (int i = 0; i < numSamples; ++i) {
      // Ease the audible gain toward its target so toggling a track or
      // dragging its volume never clicks. The fade keeps running while the
      // track decays to silence, then the loop above skips it entirely.
      smoothed += 0.002f * (targetGain - smoothed);
      if (smoothed <= 0.0001f)
        continue;

      double t = startSeconds + static_cast<double>(i) / currentSampleRate +
                 offset;
      if (loopUsable) {
        while (t >= loopEndSec)
          t -= loopLength;
        while (t < loopStartSec)
          t += loopLength;
      }

      if (t < 0.0 || t >= trackDuration ||
          (!loopUsable && t >= mainDurationSec))
        continue;

      float timeFade = 1.0f;
      if (loopUsable && fadeLoopWrap) {
        // The segment loops tightly during audition; ease the aux in and out
        // around the seam so its content jump does not click.
        const double intoLoop = t - loopStartSec;
        const double toEnd = loopEndSec - t;
        if (intoLoop < kWrapFadeSeconds)
          timeFade = std::min(
              timeFade, static_cast<float>(intoLoop / kWrapFadeSeconds));
        if (toEnd < kWrapFadeSeconds)
          timeFade =
              std::min(timeFade, static_cast<float>(toEnd / kWrapFadeSeconds));
        if (timeFade <= 0.0f)
          continue;
      }

      const double sourcePos = t * track->sampleRate;
      const int left = juce::jlimit(0, trackSamples - 1,
                                    static_cast<int>(sourcePos));
      const int right = std::min(trackSamples - 1, left + 1);
      const float fraction = static_cast<float>(sourcePos - left);
      const float amp = smoothed * timeFade;

      for (int ch = 0; ch < numChannels; ++ch) {
        const float *source =
            track->buffer.getReadPointer(std::min(ch, trackChannels - 1));
        float value = source[left] + fraction * (source[right] - source[left]);
        output.getWritePointer(ch, startSample)[i] += value * amp;
      }
    }

    track->gainSmoothed = smoothed;
  }
}

int AudioEngine::addAuxTrack(juce::AudioBuffer<float> &&buffer, int sampleRate,
                             const juce::String &name) {
  auto track = std::make_shared<AuxTrack>();
  track->buffer = std::move(buffer);
  track->sampleRate = sampleRate > 0 ? sampleRate : 44100;
  track->name = name;
  track->gainSmoothed = track->gain.load();

  const juce::SpinLock::ScopedLockType lock(auxTracksLock);
  track->id = nextAuxTrackId++;
  auxTracks.push_back(track);
  return track->id;
}

void AudioEngine::removeAuxTrack(int id) {
  const juce::SpinLock::ScopedLockType lock(auxTracksLock);
  auxTracks.erase(std::remove_if(auxTracks.begin(), auxTracks.end(),
                                 [id](const std::shared_ptr<AuxTrack> &track) {
                                   return track != nullptr && track->id == id;
                                 }),
                  auxTracks.end());
}

void AudioEngine::clearAuxTracks() {
  const juce::SpinLock::ScopedLockType lock(auxTracksLock);
  auxTracks.clear();
}

int AudioEngine::getNumAuxTracks() const {
  const juce::SpinLock::ScopedLockType lock(auxTracksLock);
  return static_cast<int>(auxTracks.size());
}

std::shared_ptr<AudioEngine::AuxTrack>
AudioEngine::getAuxTrack(int index) const {
  const juce::SpinLock::ScopedLockType lock(auxTracksLock);
  if (index < 0 || index >= static_cast<int>(auxTracks.size()))
    return nullptr;
  return auxTracks[static_cast<size_t>(index)];
}

void AudioEngine::mixVocalTracks(juce::AudioBuffer<float> &output,
                                 int startSample, int numSamples,
                                 double startSeconds, bool loopActive,
                                 double loopStartSec, double loopEndSec,
                                 double mainDurationSec, bool fadeLoopWrap) {
  // Same discipline as mixAuxTracks: snapshot once per block under a
  // try-lock; a busy lock skips this block's vocal mix rather than stalling
  // the audio thread. Vocal tracks share the song's start, so unlike aux
  // tracks there is no per-track offset.
  std::vector<std::shared_ptr<VocalTrackSource>> tracks;
  {
    const juce::SpinLock::ScopedTryLockType lock(vocalTrackSourcesLock);
    if (!lock.isLocked() || vocalTrackSources.empty())
      return;
    tracks = vocalTrackSources;
  }

  if (currentSampleRate <= 0.0 || numSamples <= 0)
    return;

  const int numChannels = output.getNumChannels();
  const double loopLength = loopEndSec - loopStartSec;
  const bool loopUsable = loopActive && loopLength > 0.0;
  constexpr double kWrapFadeSeconds = 0.005;

  for (auto &track : tracks) {
    if (track == nullptr)
      continue;

    const int trackSamples = track->buffer.getNumSamples();
    const int trackChannels = track->buffer.getNumChannels();
    if (trackSamples <= 0 || trackChannels <= 0 || track->sampleRate <= 0)
      continue;

    const double trackDuration =
        static_cast<double>(trackSamples) / track->sampleRate;
    const float targetGain = track->enabled.load() ? track->gain.load() : 0.0f;
    float smoothed = track->gainSmoothed;
    if (smoothed <= 0.0001f && targetGain <= 0.0f)
      continue; // Fully muted and settled: nothing to render.

    for (int i = 0; i < numSamples; ++i) {
      smoothed += 0.002f * (targetGain - smoothed);
      if (smoothed <= 0.0001f)
        continue;

      double t = startSeconds + static_cast<double>(i) / currentSampleRate;
      if (loopUsable) {
        while (t >= loopEndSec)
          t -= loopLength;
        while (t < loopStartSec)
          t += loopLength;
      }

      if (t < 0.0 || t >= trackDuration ||
          (!loopUsable && t >= mainDurationSec))
        continue;

      float timeFade = 1.0f;
      if (loopUsable && fadeLoopWrap) {
        const double intoLoop = t - loopStartSec;
        const double toEnd = loopEndSec - t;
        if (intoLoop < kWrapFadeSeconds)
          timeFade = std::min(
              timeFade, static_cast<float>(intoLoop / kWrapFadeSeconds));
        if (toEnd < kWrapFadeSeconds)
          timeFade =
              std::min(timeFade, static_cast<float>(toEnd / kWrapFadeSeconds));
        if (timeFade <= 0.0f)
          continue;
      }

      const double sourcePos = t * track->sampleRate;
      const int left = juce::jlimit(0, trackSamples - 1,
                                    static_cast<int>(sourcePos));
      const int right = std::min(trackSamples - 1, left + 1);
      const float fraction = static_cast<float>(sourcePos - left);
      const float amp = smoothed * timeFade;

      for (int ch = 0; ch < numChannels; ++ch) {
        const float *source =
            track->buffer.getReadPointer(std::min(ch, trackChannels - 1));
        float value = source[left] + fraction * (source[right] - source[left]);
        output.getWritePointer(ch, startSample)[i] += value * amp;
      }
    }

    track->gainSmoothed = smoothed;
  }
}

int AudioEngine::addVocalTrackSource(const juce::AudioBuffer<float> &buffer,
                                     int sampleRate,
                                     const juce::String &name) {
  auto track = std::make_shared<VocalTrackSource>();
  track->buffer.makeCopyOf(buffer);
  track->sampleRate = sampleRate > 0 ? sampleRate : 44100;
  track->name = name;
  track->gainSmoothed = track->gain.load();

  const juce::SpinLock::ScopedLockType lock(vocalTrackSourcesLock);
  track->id = nextVocalTrackSourceId++;
  vocalTrackSources.push_back(track);
  return track->id;
}

void AudioEngine::removeVocalTrackSource(int id) {
  const juce::SpinLock::ScopedLockType lock(vocalTrackSourcesLock);
  vocalTrackSources.erase(
      std::remove_if(vocalTrackSources.begin(), vocalTrackSources.end(),
                     [id](const std::shared_ptr<VocalTrackSource> &track) {
                       return track != nullptr && track->id == id;
                     }),
      vocalTrackSources.end());
}

void AudioEngine::clearVocalTrackSources() {
  const juce::SpinLock::ScopedLockType lock(vocalTrackSourcesLock);
  vocalTrackSources.clear();
}

int AudioEngine::getNumVocalTrackSources() const {
  const juce::SpinLock::ScopedLockType lock(vocalTrackSourcesLock);
  return static_cast<int>(vocalTrackSources.size());
}

std::shared_ptr<AudioEngine::VocalTrackSource>
AudioEngine::getVocalTrackSource(int index) const {
  const juce::SpinLock::ScopedLockType lock(vocalTrackSourcesLock);
  if (index < 0 || index >= static_cast<int>(vocalTrackSources.size()))
    return nullptr;
  return vocalTrackSources[static_cast<size_t>(index)];
}

void AudioEngine::changeListenerCallback(juce::ChangeBroadcaster *source) {}

void AudioEngine::publishWaveform(const juce::AudioBuffer<float> &buffer,
                                  int sampleRate) {
  {
    const juce::SpinLock::ScopedLockType lock(pendingWaveformLock);
    // Release the previously retired buffer here, on the message thread, so
    // the audio thread's move-assignment in applyPendingWaveformSwap() never
    // has to free anything.
    retiredWaveform.setSize(0, 0);
    pendingWaveform = buffer;
    pendingWaveformSampleRate = sampleRate;
  }
  waveformSwapPending.store(true, std::memory_order_release);
}

void AudioEngine::applyPendingWaveformSwap() {
  const juce::SpinLock::ScopedTryLockType pendingLock(pendingWaveformLock);
  if (!pendingLock.isLocked())
    return; // A publish is in flight; pick it up on the next block.

  const juce::SpinLock::ScopedTryLockType lock(waveformLock);
  if (!lock.isLocked())
    return;

  if (!waveformSwapPending.load(std::memory_order_acquire))
    return;

  const int newLength = pendingWaveform.getNumSamples();

  // Blend the outgoing audio into the head of the incoming buffer at the
  // playhead. Both buffers are versions of the same timeline and are identical
  // outside the re-rendered region, so the ramp is linear (smoothstep-weighted)
  // rather than equal-power: cos/sin sums to sqrt(2) on correlated content and
  // would trade the click for a level bump. Nothing before the playhead is
  // touched.
  const int64_t position = currentPosition.load();
  if (playing.load() && newLength > 0 && position >= 0 &&
      position < static_cast<int64_t>(newLength) &&
      currentWaveform.getNumSamples() > position) {
    const int available = static_cast<int>(
        std::min<int64_t>(newLength - position,
                          currentWaveform.getNumSamples() - position));
    const int fadeSamples = std::min(kWaveformSwapFadeSamples, available);
    const int channels =
        std::min(pendingWaveform.getNumChannels(),
                 currentWaveform.getNumChannels());

    for (int channel = 0; channel < channels; ++channel) {
      const float *outgoing =
          currentWaveform.getReadPointer(channel, static_cast<int>(position));
      float *incoming =
          pendingWaveform.getWritePointer(channel, static_cast<int>(position));
      for (int sample = 0; sample < fadeSamples; ++sample) {
        const float t =
            static_cast<float>(sample) / static_cast<float>(fadeSamples);
        const float weight = t * t * (3.0f - 2.0f * t);
        incoming[sample] =
            outgoing[sample] + weight * (incoming[sample] - outgoing[sample]);
      }
    }
  }

  retiredWaveform = std::move(currentWaveform);
  currentWaveform = std::move(pendingWaveform);
  waveformSampleRate = pendingWaveformSampleRate;

  if (currentSampleRate > 0)
    playbackRatio = static_cast<double>(waveformSampleRate) / currentSampleRate;
  else
    playbackRatio = 1.0;

  waveformSwapPending.store(false, std::memory_order_release);
}

void AudioEngine::loadWaveform(const juce::AudioBuffer<float> &buffer,
                               int sampleRate, bool preservePosition) {
  const int64_t newLength = buffer.getNumSamples();

  // An incremental resynthesis commit that lands during playback goes through
  // the deferred handoff: stopping the transport and deep-copying under
  // waveformLock would emit hard silence on both edges of the swap, which is
  // audible as a click for every render the user triggers while playing.
  if (preservePosition && playing.load()) {
    publishWaveform(buffer, sampleRate);
  } else {
    const juce::SpinLock::ScopedLockType lock(waveformLock);

    // Drop any handoff that has not been picked up yet; this buffer supersedes
    // it, and leaving the flag set would overwrite us on the next block.
    waveformSwapPending.store(false, std::memory_order_release);
    {
      const juce::SpinLock::ScopedLockType pending(pendingWaveformLock);
      pendingWaveform.setSize(0, 0);
      retiredWaveform.setSize(0, 0);
    }

    currentWaveform = buffer;
    waveformSampleRate = sampleRate;

    if (!preservePosition) {
      currentPosition.store(0);
      fractionalPosition = 0.0;
    }

    // Update playback ratio for sample rate conversion
    if (currentSampleRate > 0)
      playbackRatio =
          static_cast<double>(waveformSampleRate) / currentSampleRate;
    else
      playbackRatio = 1.0;

    interpolator.reset();
  }

  if (loopEnabled.load()) {
    auto loopStart = loopStartSample.load();
    auto loopEnd = loopEndSample.load();
    loopStart = juce::jlimit<int64_t>(0, newLength, loopStart);
    loopEnd = juce::jlimit<int64_t>(0, newLength, loopEnd);
    loopStartSample.store(loopStart);
    loopEndSample.store(loopEnd);
    if (loopEnd <= loopStart)
      loopEnabled.store(false);
  }
}

void AudioEngine::play() {
  if (currentWaveform.getNumSamples() == 0) {
    return;
  }

  playing = true;
}

void AudioEngine::pause() { playing = false; }

void AudioEngine::stop() {
  playing = false;

  const juce::SpinLock::ScopedLockType lock(waveformLock);
  currentPosition.store(0);
  interpolator.reset();
  fractionalPosition = 0.0;
}

void AudioEngine::seek(double timeSeconds) {
  const juce::SpinLock::ScopedLockType lock(waveformLock);
  int64_t newPos = static_cast<int64_t>(timeSeconds * waveformSampleRate);
  newPos = juce::jlimit<int64_t>(0, currentWaveform.getNumSamples(), newPos);
  currentPosition.store(newPos);
  interpolator.reset();
  fractionalPosition = 0.0;
}

void AudioEngine::setLoopRange(double startSeconds, double endSeconds) {
  if (startSeconds > endSeconds)
    std::swap(startSeconds, endSeconds);

  const juce::SpinLock::ScopedLockType lock(waveformLock);
  const int64_t waveformLength = currentWaveform.getNumSamples();
  int64_t startSample =
      static_cast<int64_t>(startSeconds * waveformSampleRate);
  int64_t endSample = static_cast<int64_t>(endSeconds * waveformSampleRate);

  startSample = juce::jlimit<int64_t>(0, waveformLength, startSample);
  endSample = juce::jlimit<int64_t>(0, waveformLength, endSample);

  loopStartSample.store(startSample);
  loopEndSample.store(endSample);
  loopEnabled.store(endSample > startSample);
}

void AudioEngine::setLoopEnabled(bool enabled) {
  if (enabled && loopEndSample.load() <= loopStartSample.load())
    loopEnabled.store(false);
  else
    loopEnabled.store(enabled);
}

void AudioEngine::clearLoopRange() {
  loopEnabled.store(false);
  loopStartSample.store(0);
  loopEndSample.store(0);
}

void AudioEngine::beginAuditionLoop(const juce::AudioBuffer<float> &buffer,
                                    int sampleRate, bool seamless,
                                    double songStartSeconds) {
  if (buffer.getNumSamples() <= 0)
    return;

  const juce::SpinLock::ScopedLockType lock(waveformLock);
  constexpr int kTransitionSamples = 4096;
  if (auditionActive.load() && auditionWaveform.getNumSamples() > 0) {
    previousAuditionWaveform.makeCopyOf(auditionWaveform);
    previousAuditionSampleRate = auditionSampleRate;
    previousAuditionReadPosition.store(auditionReadPosition.load());
    auditionTransitionSamplesTotal.store(kTransitionSamples);
    auditionTransitionSamplesRemaining.store(kTransitionSamples);
  } else {
    previousAuditionWaveform.setSize(0, 0);
    auditionTransitionSamplesTotal.store(0);
    auditionTransitionSamplesRemaining.store(0);
  }
  // Drag feedback keeps its place in the segment across a pitch change.
  const bool keepPlace = !seamless && auditionActive.load() &&
                         auditionWaveform.getNumSamples() > 0;
  const double relative =
      keepPlace ? auditionReadPosition.load() / auditionWaveform.getNumSamples() : 0.0;
  auditionWaveform.makeCopyOf(buffer);
  auditionSampleRate = sampleRate > 0 ? sampleRate : waveformSampleRate;
  auditionSeamless.store(seamless);
  auditionSongStartSeconds.store(songStartSeconds);
  auditionPosition.store(0);
  auditionReadPosition.store(
      keepPlace ? juce::jlimit(0.0, static_cast<double>(buffer.getNumSamples() - 1),
                               relative * buffer.getNumSamples())
                : 0.0);
  auditionActive.store(true);
  interpolator.reset();
  playing.store(true);
}

void AudioEngine::endAuditionLoop() {
  const juce::SpinLock::ScopedLockType lock(waveformLock);
  auditionActive.store(false);
  auditionSongStartSeconds.store(-1.0);
  auditionPosition.store(0);
  auditionReadPosition.store(0.0);
  previousAuditionWaveform.setSize(0, 0);
  previousAuditionReadPosition.store(0.0);
  auditionTransitionSamplesTotal.store(0);
  auditionTransitionSamplesRemaining.store(0);
  interpolator.reset();
}

double AudioEngine::getPosition() const {
  return static_cast<double>(currentPosition.load()) / waveformSampleRate;
}

double AudioEngine::getDuration() const {
  if (currentWaveform.getNumSamples() == 0)
    return 0.0;
  return static_cast<double>(currentWaveform.getNumSamples()) /
         waveformSampleRate;
}

void AudioEngine::setVolumeDb(float dB) {
  // Clamp dB to range: -12 dB to +12 dB (symmetric around 0)
  dB = juce::jlimit(-12.0f, 12.0f, dB);
  // Convert dB to linear gain: gain = 10^(dB/20)
  float gain = juce::Decibels::decibelsToGain(dB, -60.0f);
  volumeGain.store(gain);
}

float AudioEngine::getVolumeDb() const {
  float gain = volumeGain.load();
  return juce::Decibels::gainToDecibels(gain, -60.0f);
}
