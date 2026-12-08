// Kinu Tune - Copyright (C) 2026 Keinoaza
// Part of Kinu Tune, a modified version of PitchNet. Licensed under the GNU
// Affero General Public License, version 3. See LICENSE and MODIFICATIONS.md.
#include "VocalTrackSet.h"

juce::Colour VocalTrackSet::colourForIndex(int index)
{
    static constexpr juce::uint32 palette[] = {
        0xFF3A7BD5u, // sapphire blue (lead)
        0xFFFF8A3Du, // orange
        0xFF4CC38Au, // green
        0xFF9B7BFFu, // violet
        0xFFFF6FA5u, // pink
        0xFFF5C542u, // yellow
    };
    constexpr int paletteSize =
        static_cast<int>(sizeof(palette) / sizeof(palette[0]));
    const int i = ((index % paletteSize) + paletteSize) % paletteSize;
    return juce::Colour(palette[i]);
}

VocalTrack &VocalTrackSet::addTrack(const juce::String &name)
{
    auto track = std::make_unique<VocalTrack>();
    track->name = name;
    track->colour = colourForIndex(getNumTracks());
    tracks.push_back(std::move(track));
    return *tracks.back();
}

void VocalTrackSet::removeTrack(int index)
{
    if (index < 0 || index >= getNumTracks())
        return;

    tracks.erase(tracks.begin() + index);
    if (activeIndex == index)
        activeIndex = -1;
    else if (activeIndex > index)
        --activeIndex;
}

void VocalTrackSet::clear()
{
    tracks.clear();
    activeIndex = -1;
}
