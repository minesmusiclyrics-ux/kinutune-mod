// Kinu Tune - Copyright (C) 2026 Keinoaza
// Part of Kinu Tune, a modified version of PitchNet. Licensed under the GNU
// Affero General Public License, version 3. See LICENSE and MODIFICATIONS.md.
#pragma once

#include "../JuceHeader.h"
#include "../Audio/AudioEngine.h"
#include <functional>
#include <memory>
#include <vector>

// Standalone-only strip along the bottom of the editor window: the auxiliary
// ("backing") tracks the AudioEngine mixes in sync with the transport and the
// drag audition - a backing track ("oke"), a harmony guide, a chorus, etc.
// Each row edits its AudioEngine::AuxTrack directly through the track's
// atomics; loading a file and removing a track change engine state, so those
// go through the callbacks for the owner (MainComponent) to perform.
class AuxTrackPanel : public juce::Component
{
public:
    AuxTrackPanel();
    ~AuxTrackPanel() override;

    // The "add track" button was pressed: the owner shows a file chooser and
    // loads the chosen file into the engine, then calls refresh().
    std::function<void()> onAddTrackRequested;
    // A row's remove button was pressed: the owner removes the track from the
    // engine, then calls refresh().
    std::function<void(int trackId)> onRemoveTrackRequested;

    // Rebuilds the rows from the engine's current track list.
    void refresh(std::vector<std::shared_ptr<AudioEngine::AuxTrack>> tracks);

    void paint(juce::Graphics &g) override;
    void resized() override;

private:
    void layoutRows();

    juce::Label titleLabel;
    juce::TextButton addButton;
    juce::Viewport viewport;
    juce::Component content;
    juce::Label emptyLabel;
    std::vector<std::unique_ptr<juce::Component>> rows;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AuxTrackPanel)
};
