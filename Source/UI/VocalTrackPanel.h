// Kinu Tune - Copyright (C) 2026 Keinoaza
// Part of Kinu Tune, a modified version of PitchNet. Licensed under the GNU
// Affero General Public License, version 3. See LICENSE and MODIFICATIONS.md.
#pragma once

#include "../JuceHeader.h"
#include <functional>
#include <memory>
#include <vector>

// Standalone-only strip above the aux track panel: the vocal tracks of a
// multi-track session (lead, harmony, chorus...). Clicking a row's colour
// swatch or name makes that track the active one - the only track whose
// notes can be edited. Every other track stays audible and visible (as
// piano-roll ghost notes) but is never an edit target.
//
// The panel is a pure view: the owner (MainComponent) supplies row data via
// refresh() and performs every state change through the callbacks.
class VocalTrackPanel : public juce::Component
{
public:
    VocalTrackPanel();
    ~VocalTrackPanel() override;

    struct RowData
    {
        juce::String name;
        juce::Colour colour;
        float volumeDb = 0.0f;
        bool enabled = true;
        bool active = false;
    };

    // The "add track" button: the owner shows a file chooser, analyses the
    // chosen file as a new track and activates it.
    std::function<void()> onAddTrackRequested;
    // A row's swatch or name was clicked: make that track active.
    std::function<void(int index)> onTrackSelected;
    // A row's remove button: the owner drops the track (and its engine
    // playback source), then calls refresh().
    std::function<void(int index)> onRemoveTrackRequested;
    // A row's volume slider moved (dB). No refresh follows; the owner
    // applies it to the track's Project / engine source directly.
    std::function<void(int index, float volumeDb)> onVolumeChanged;
    // A row's ON toggle changed (non-active rows only; the active track
    // always sounds, so its toggle is disabled).
    std::function<void(int index, bool enabled)> onEnabledChanged;

    // Rebuilds the rows from the owner's current track list.
    void refresh(std::vector<RowData> tracks);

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

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VocalTrackPanel)
};
