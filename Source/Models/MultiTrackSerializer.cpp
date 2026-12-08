// Kinu Tune - Copyright (C) 2026 Keinoaza
// Part of Kinu Tune, a modified version of PitchNet. Licensed under the GNU
// Affero General Public License, version 3. See LICENSE and MODIFICATIONS.md.
#include "MultiTrackSerializer.h"
#include "ProjectSerializer.h"

namespace
{
const char *const kFormatMarker = "kinutune-multitrack";
} // namespace

bool MultiTrackSerializer::isMultiTrackJson(const juce::var &json)
{
    return json.isObject() &&
           json.getProperty("format", "").toString() == kFormatMarker &&
           json.getProperty("tracks", juce::var()).isArray();
}

juce::var MultiTrackSerializer::toJson(const VocalTrackSet &set,
                                       const Project &activeProject)
{
    auto *obj = new juce::DynamicObject();
    obj->setProperty("format", kFormatMarker);
    obj->setProperty("multiTrackVersion", CONTAINER_VERSION);
    obj->setProperty("activeTrack", set.getActiveIndex());

    juce::Array<juce::var> tracksArray;
    for (int i = 0; i < set.getNumTracks(); ++i)
    {
        const auto *track = set.getTrack(i);
        if (track == nullptr)
            continue;

        auto *trackObj = new juce::DynamicObject();
        trackObj->setProperty("name", track->name);
        trackObj->setProperty("colour", track->colour.toString());
        trackObj->setProperty("enabled", track->enabled);

        // The active track's Project is the controller's; every other
        // track's Project is stored in its slot. A track whose slot is
        // unexpectedly empty serializes as an empty project rather than
        // failing the whole save.
        const Project *project = nullptr;
        Project emptyProject;
        if (i == set.getActiveIndex())
            project = &activeProject;
        else if (track->project != nullptr)
            project = track->project.get();
        else
            project = &emptyProject;

        trackObj->setProperty(
            "project", ProjectSerializer::toJson(*project, true, true));
        tracksArray.add(juce::var(trackObj));
    }
    obj->setProperty("tracks", tracksArray);

    return juce::var(obj);
}

bool MultiTrackSerializer::fromJson(const juce::var &json,
                                    VocalTrackSet &set,
                                    std::unique_ptr<Project> &activeProject)
{
    activeProject.reset();
    set.clear();

    if (!isMultiTrackJson(json))
        return false;

    const int version =
        static_cast<int>(json.getProperty("multiTrackVersion", 0));
    if (version < 1 || version > CONTAINER_VERSION)
        return false;

    const auto tracksVar = json.getProperty("tracks", juce::var());
    const auto *tracksArray = tracksVar.getArray();
    if (tracksArray == nullptr || tracksArray->isEmpty())
        return false;

    int activeIndex =
        static_cast<int>(json.getProperty("activeTrack", 0));
    if (activeIndex < 0 || activeIndex >= tracksArray->size())
        activeIndex = 0;

    for (int i = 0; i < tracksArray->size(); ++i)
    {
        const auto trackVar = tracksArray->getReference(i);
        auto &track = set.addTrack(trackVar.getProperty("name", "").toString());
        track.colour = juce::Colour::fromString(
            trackVar.getProperty("colour", "").toString());
        track.enabled =
            static_cast<bool>(trackVar.getProperty("enabled", true));

        auto project = std::make_unique<Project>();
        if (!ProjectSerializer::fromJson(
                *project, trackVar.getProperty("project", juce::var())))
        {
            set.clear();
            return false;
        }

        if (i == activeIndex)
            activeProject = std::move(project);
        else
            track.project = std::move(project);
    }

    set.setActiveIndex(activeIndex);
    if (activeProject == nullptr)
    {
        set.clear();
        return false;
    }
    return true;
}

bool MultiTrackSerializer::saveToFile(const VocalTrackSet &set,
                                      const Project &activeProject,
                                      const juce::File &file)
{
    auto jsonString =
        juce::JSON::toString(toJson(set, activeProject), true);
    return file.replaceWithText(jsonString);
}
