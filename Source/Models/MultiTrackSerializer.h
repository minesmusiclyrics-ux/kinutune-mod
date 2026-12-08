// Kinu Tune - Copyright (C) 2026 Keinoaza
// Part of Kinu Tune, a modified version of PitchNet. Licensed under the GNU
// Affero General Public License, version 3. See LICENSE and MODIFICATIONS.md.
#pragma once

#include "../JuceHeader.h"
#include "Project.h"
#include "VocalTrackSet.h"
#include <memory>

/**
 * Serializes a standalone multi-track session (a VocalTrackSet plus the
 * active track's Project, which lives in the EditorController) into one
 * .pitchnet document.
 *
 * Format: a JSON object marked with "format": "kinutune-multitrack" whose
 * "tracks" array holds one entry per vocal track - display metadata plus
 * the track's full single-track project JSON exactly as ProjectSerializer
 * writes it. Documents without the marker are legacy single-track projects
 * and keep loading through ProjectSerializer unchanged.
 */
class MultiTrackSerializer
{
public:
    static constexpr int CONTAINER_VERSION = 1;

    static bool isMultiTrackJson(const juce::var &json);

    // The active track's Project is passed separately because the set's own
    // slot for it is empty while it is installed in the controller.
    static juce::var toJson(const VocalTrackSet &set,
                            const Project &activeProject);

    // Rebuilds the set and hands back the active track's Project (to be
    // installed in the controller). On failure the set is left cleared.
    static bool fromJson(const juce::var &json, VocalTrackSet &set,
                         std::unique_ptr<Project> &activeProject);

    static bool saveToFile(const VocalTrackSet &set,
                           const Project &activeProject,
                           const juce::File &file);

private:
    MultiTrackSerializer() = delete;
};
