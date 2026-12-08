// Kinu Tune - Copyright (C) 2026 Keinoaza
// Part of Kinu Tune, a modified version of PitchNet. Licensed under the GNU
// Affero General Public License, version 3. See LICENSE and MODIFICATIONS.md.
#pragma once

#include "../JuceHeader.h"
#include "Project.h"
#include <memory>
#include <vector>

/**
 * One vocal track of a standalone multi-track session: a lead, a harmony, a
 * chorus line - each an independent Project with its own audio, notes and
 * rendered (pitch-corrected) waveform. Edits never leak between tracks
 * because only the active track's Project is ever handed to the editor (the
 * piano roll, the inspector, the macros); the others are display/playback
 * data only.
 */
struct VocalTrack
{
    // The track's Project while the track is INACTIVE. While the track is
    // the active one its Project is installed in the EditorController
    // instead and this slot is empty; it is refilled when another track
    // takes over. At most one track (the active one) has a null project.
    std::unique_ptr<Project> project;

    juce::String name;
    juce::Colour colour;
    bool enabled = true;

    // Id of the AudioEngine vocal source mirroring this track's rendered
    // waveform for playback while the track is inactive; -1 when the track
    // is not mirrored (it is active, or has no audio yet).
    int engineSourceId = -1;
};

/**
 * The set of vocal tracks of one standalone session, plus which of them is
 * active (being edited). Owned by MainComponent; plugin mode never uses it.
 */
class VocalTrackSet
{
public:
    int getNumTracks() const
    {
        return static_cast<int>(tracks.size());
    }

    VocalTrack *getTrack(int index)
    {
        if (index < 0 || index >= getNumTracks())
            return nullptr;
        return tracks[static_cast<size_t>(index)].get();
    }

    const VocalTrack *getTrack(int index) const
    {
        if (index < 0 || index >= getNumTracks())
            return nullptr;
        return tracks[static_cast<size_t>(index)].get();
    }

    int getActiveIndex() const { return activeIndex; }
    void setActiveIndex(int index) { activeIndex = index; }

    VocalTrack *getActiveTrack() { return getTrack(activeIndex); }

    // Appends a track with the next palette colour and returns it. Does not
    // change the active index; the caller activates it explicitly.
    VocalTrack &addTrack(const juce::String &name);

    // Removes a track. Callers must not remove the active track while its
    // Project is installed in the controller; activate another track first.
    void removeTrack(int index);

    void clear();

    // Fixed palette, cycled by track index: saturated hues that stay
    // distinguishable on the dark piano-roll background.
    static juce::Colour colourForIndex(int index);

private:
    std::vector<std::unique_ptr<VocalTrack>> tracks;
    int activeIndex = -1;
};
