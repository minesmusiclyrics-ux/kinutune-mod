// =============================================================================
// MainComponent member functions for standalone multi-track vocal sessions.
//
// A session holds one independent Project per vocal track (lead, harmony,
// chorus...). The structural rule that keeps tracks from contaminating each
// other: only the ACTIVE track's Project is ever installed in the
// EditorController. The piano roll, inspector, macros and undo history all
// bind to that one project, so no edit operation can reach another track's
// notes. Non-active tracks are present only as
//   - ghost layers in the piano roll (read-only drawing), and
//   - playback sources in the AudioEngine (copies of their rendered
//     waveforms).
// Switching tracks is an explicit user action (the vocal track panel), and
// it clears the undo history, whose actions point into the old project.
// =============================================================================

#include "../MainComponent.h"
#include "../../Models/MultiTrackSerializer.h"
#include "../../Models/ProjectSerializer.h"
#include "../../Utils/AppLogger.h"
#include "../../Utils/Localization.h"
#include "../../Utils/SHA256Utils.h"
#include "../Components/StyledMessageBox.h"

void MainComponent::ensureVocalTrackSet() {
  if (isPluginMode() || vocalTrackSet.getNumTracks() > 0)
    return;

  auto *project = getProject();
  if (project == nullptr)
    return;

  juce::String name;
  const auto audioFile = project->getFilePath();
  if (audioFile != juce::File{})
    name = audioFile.getFileNameWithoutExtension();
  if (name.isEmpty())
    name = project->getName();

  vocalTrackSet.addTrack(name);
  vocalTrackSet.setActiveIndex(0);
}

Project *MainComponent::getVocalTrackProject(int index) {
  if (index == vocalTrackSet.getActiveIndex())
    return getProject();
  auto *track = vocalTrackSet.getTrack(index);
  return track != nullptr ? track->project.get() : nullptr;
}

std::shared_ptr<AudioEngine::VocalTrackSource>
MainComponent::findVocalTrackSource(int sourceId) {
  auto *engine =
      editorController ? editorController->getAudioEngine() : nullptr;
  if (engine == nullptr || sourceId < 0)
    return nullptr;
  const int count = engine->getNumVocalTrackSources();
  for (int i = 0; i < count; ++i) {
    auto source = engine->getVocalTrackSource(i);
    if (source != nullptr && source->id == sourceId)
      return source;
  }
  return nullptr;
}

void MainComponent::syncVocalTrackEngineSource(int index) {
  auto *track = vocalTrackSet.getTrack(index);
  auto *engine =
      editorController ? editorController->getAudioEngine() : nullptr;
  if (track == nullptr || engine == nullptr)
    return;

  removeVocalTrackEngineSource(index);
  if (track->project == nullptr)
    return;

  auto &audioData = track->project->getAudioData();
  if (audioData.waveform.getNumSamples() == 0)
    return;

  track->engineSourceId = engine->addVocalTrackSource(
      audioData.waveform, audioData.sampleRate, track->name);
  if (auto source = findVocalTrackSource(track->engineSourceId)) {
    source->gain.store(
        juce::Decibels::decibelsToGain(track->project->getVolume()));
    source->enabled.store(track->enabled);
  }
}

void MainComponent::removeVocalTrackEngineSource(int index) {
  auto *track = vocalTrackSet.getTrack(index);
  if (track == nullptr || track->engineSourceId < 0)
    return;
  if (auto *engine =
          editorController ? editorController->getAudioEngine() : nullptr)
    engine->removeVocalTrackSource(track->engineSourceId);
  track->engineSourceId = -1;
}

void MainComponent::activateVocalTrack(int index) {
  if (isPluginMode() || editorController == nullptr)
    return;
  if (index < 0 || index >= vocalTrackSet.getNumTracks())
    return;

  const int current = vocalTrackSet.getActiveIndex();
  if (index == current)
    return;

  cancelDraggedNoteAudition();

  // Stash the outgoing track's Project into its slot and mirror its
  // rendered waveform into the engine, so it keeps sounding.
  if (auto *currentTrack = vocalTrackSet.getTrack(current)) {
    currentTrack->project = editorController->takeProject();
    syncVocalTrackEngineSource(current);
  }

  // The incoming track becomes the main waveform; drop its mirror.
  removeVocalTrackEngineSource(index);
  auto *nextTrack = vocalTrackSet.getTrack(index);
  std::unique_ptr<Project> nextProject =
      nextTrack != nullptr ? std::move(nextTrack->project) : nullptr;
  if (nextProject == nullptr) {
    // A brand-new track: match the standalone load flow's defaults. An
    // existing track's Project keeps its own saved settings untouched.
    nextProject = std::make_unique<Project>();
    nextProject->setTimelineDisplayMode(TimelineDisplayMode::Time);
  }
  editorController->setProject(std::move(nextProject));
  vocalTrackSet.setActiveIndex(index);

  // History actions point into the old project; never let them run against
  // the new one.
  if (undoManager)
    undoManager->clear();

  auto *project = getProject();
  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  parameterPanel.setProject(project);
  parameterPanel.setSelectedNote(nullptr);
  if (project != nullptr) {
    toolbar.setTotalTime(project->getAudioData().getDuration());
    toolbar.setLoopEnabled(project->getLoopRange().enabled);
    toolbar.setTransportEnabled(true);

    if (auto *engine = editorController->getAudioEngine()) {
      try {
        engine->loadWaveform(project->getAudioData().waveform,
                             project->getAudioData().sampleRate, true);
        const auto &loopRange = project->getLoopRange();
        if (loopRange.enabled)
          engine->setLoopRange(loopRange.startSeconds, loopRange.endSeconds);
        engine->setLoopEnabled(loopRange.enabled);
        engine->setVolumeDb(project->getVolume());
      } catch (...) {
      }
    }

    if (hasAnalyzedProject())
      fitAnalyzedPitchRangeToView(*project);
  }

  refreshVocalTrackUi();
  repaint();
}

void MainComponent::openVocalTrackFileChooser() {
  if (vocalFileChooser != nullptr)
    return;

  vocalFileChooser = std::make_unique<juce::FileChooser>(
      TR("vt.chooser_title"), juce::File{},
      "*.wav;*.mp3;*.flac;*.aiff;*.ogg;*.m4a");

  auto chooserFlags = juce::FileBrowserComponent::openMode |
                      juce::FileBrowserComponent::canSelectFiles;
  juce::Component::SafePointer<MainComponent> safeThis(this);
  vocalFileChooser->launchAsync(
      chooserFlags, [safeThis](const juce::FileChooser &fc) {
        if (safeThis == nullptr)
          return;
        auto file = fc.getResult();
        safeThis->vocalFileChooser.reset();
        if (file.existsAsFile())
          safeThis->loadVocalTrackFile(file);
      });
}

void MainComponent::loadVocalTrackFile(const juce::File &file) {
  if (isPluginMode() || isLoadingAudio.load())
    return;

  ensureVocalTrackSet();
  vocalTrackSet.addTrack(file.getFileNameWithoutExtension());
  const int index = vocalTrackSet.getNumTracks() - 1;

  // Activate the fresh track (its slot is empty, so an empty Project is
  // installed), then run the standard load flow: analysis and pitch
  // detection fill that Project, exactly like a first-track load.
  activateVocalTrack(index);
  loadAudioFile(file);
}

void MainComponent::removeVocalTrack(int index) {
  if (isPluginMode())
    return;
  if (index < 0 || index >= vocalTrackSet.getNumTracks())
    return;
  if (vocalTrackSet.getNumTracks() <= 1)
    return; // A session always keeps at least one track.

  if (index == vocalTrackSet.getActiveIndex()) {
    // Activate a neighbour first; this also stashes this track's Project
    // back into its slot, after which it can be dropped safely.
    activateVocalTrack(index == 0 ? 1 : index - 1);
  }

  removeVocalTrackEngineSource(index);
  vocalTrackSet.removeTrack(index);
  refreshVocalTrackUi();
  repaint();
}

void MainComponent::setVocalTrackVolumeDb(int index, float volumeDb) {
  if (auto *project = getVocalTrackProject(index)) {
    project->setVolume(volumeDb);
    project->setModified(true);
  }

  if (index == vocalTrackSet.getActiveIndex()) {
    if (auto *engine =
            editorController ? editorController->getAudioEngine() : nullptr)
      engine->setVolumeDb(volumeDb);
    return;
  }

  auto *track = vocalTrackSet.getTrack(index);
  if (track == nullptr)
    return;
  if (auto source = findVocalTrackSource(track->engineSourceId))
    source->gain.store(juce::Decibels::decibelsToGain(volumeDb));
}

void MainComponent::setVocalTrackEnabled(int index, bool enabled) {
  auto *track = vocalTrackSet.getTrack(index);
  if (track == nullptr)
    return;
  track->enabled = enabled;

  if (auto source = findVocalTrackSource(track->engineSourceId))
    source->enabled.store(enabled);
}

void MainComponent::refreshVocalTrackUi() {
  if (isPluginMode())
    return;

  // Ghost layers: every non-active track with a stored Project. The active
  // track is excluded - its notes are the editable ones, drawn by the
  // normal path.
  std::vector<PianoRollComponent::GhostNoteLayer> layers;
  std::vector<VocalTrackPanel::RowData> rows;
  for (int i = 0; i < vocalTrackSet.getNumTracks(); ++i) {
    auto *track = vocalTrackSet.getTrack(i);
    if (track == nullptr)
      continue;

    const bool active = i == vocalTrackSet.getActiveIndex();
    if (!active) {
      if (auto *project = track->project.get())
        layers.push_back({project, track->colour});
    }

    VocalTrackPanel::RowData row;
    row.name = track->name;
    row.colour = track->colour;
    row.enabled = track->enabled;
    row.active = active;
    if (auto *project = getVocalTrackProject(i))
      row.volumeDb = project->getVolume();
    rows.push_back(std::move(row));
  }
  pianoRoll.setGhostNoteLayers(std::move(layers));
  vocalTrackPanel.refresh(std::move(rows));
}

void MainComponent::resetVocalTrackSet() {
  if (auto *engine =
          editorController ? editorController->getAudioEngine() : nullptr)
    engine->clearVocalTrackSources();
  vocalTrackSet.clear();
  multiTrackFilePath = juce::File{};
  pianoRoll.setGhostNoteLayers({});
}

void MainComponent::adoptLoadedProjectAsTrackSet() {
  if (isPluginMode())
    return;

  resetVocalTrackSet();
  ensureVocalTrackSet();
  refreshVocalTrackUi();
}

bool MainComponent::openMultiTrackFile(const juce::File &file,
                                       const juce::var &json) {
  VocalTrackSet newSet;
  std::unique_ptr<Project> activeProject;
  if (!MultiTrackSerializer::fromJson(json, newSet, activeProject) ||
      activeProject == nullptr) {
    StyledMessageBox::show(this, TR("dialog.open_failed"),
                           TR("dialog.project_load_failed") + "\n" +
                               file.getFullPathName(),
                           StyledMessageBox::WarningIcon);
    return false;
  }

  resetVocalTrackSet();
  if (undoManager)
    undoManager->clear();

  vocalTrackSet = std::move(newSet);
  activeProject->setProjectFilePath(file);
  if (editorController)
    editorController->setProject(std::move(activeProject));
  multiTrackFilePath = file;

  auto *project = getProject();
  if (project == nullptr)
    return false;

  pianoRoll.setProject(project);
  pianoRollView.setProject(project);
  restoreProjectPresentation();
  parameterPanel.setProject(project);
  parameterPanel.setSelectedNote(nullptr);
  toolbar.setTotalTime(project->getAudioData().getDuration());
  toolbar.setLoopEnabled(project->getLoopRange().enabled);
  toolbar.setTransportEnabled(true);

  if (auto *engine =
          editorController ? editorController->getAudioEngine() : nullptr) {
    try {
      engine->loadWaveform(project->getAudioData().waveform,
                           project->getAudioData().sampleRate);
      const auto &loopRange = project->getLoopRange();
      if (loopRange.enabled)
        engine->setLoopRange(loopRange.startSeconds, loopRange.endSeconds);
      engine->setLoopEnabled(loopRange.enabled);
      engine->setVolumeDb(project->getVolume());
    } catch (...) {
    }
  }

  // Mirror every non-active track into the engine for playback.
  for (int i = 0; i < vocalTrackSet.getNumTracks(); ++i)
    if (i != vocalTrackSet.getActiveIndex())
      syncVocalTrackEngineSource(i);

  if (hasAnalyzedProject())
    fitAnalyzedPitchRangeToView(*project);
  refreshVocalTrackUi();
  repaint();
  return true;
}

bool MainComponent::saveProjectToFile(const juce::File &file) {
  auto *project = getProject();
  if (project == nullptr)
    return false;

  if (!isPluginMode() && vocalTrackSet.getNumTracks() > 1) {
    // Keep every track's audio hash current, like the single-track save
    // does for its one project.
    for (int i = 0; i < vocalTrackSet.getNumTracks(); ++i) {
      if (auto *trackProject = getVocalTrackProject(i)) {
        const auto audioFile = trackProject->getFilePath();
        if (audioFile.existsAsFile())
          trackProject->setAudioSha256(SHA256Utils::fileSHA256(audioFile));
      }
    }
    return MultiTrackSerializer::saveToFile(vocalTrackSet, *project, file);
  }

  return ProjectSerializer::saveToFile(*project, file);
}
