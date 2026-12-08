// Kinu Tune - Copyright (C) 2026 Keinoaza
// Part of Kinu Tune, a modified version of PitchNet. Licensed under the GNU
// Affero General Public License, version 3. See LICENSE and MODIFICATIONS.md.
#include "AuxTrackPanel.h"
#include "../Utils/Localization.h"
#include "../Utils/UI/Theme.h"
#include "Components/AppFont.h"
#include <cmath>

namespace
{
constexpr int kRowHeight = 36;
constexpr int kHeaderHeight = 30;

juce::String formatOffset(double seconds)
{
    const int ms = static_cast<int>(std::lround(seconds * 1000.0));
    if (ms > 0)
        return "+" + juce::String(ms) + " ms";
    if (ms < 0)
        return juce::String(ms) + " ms";
    return "0 ms";
}

// One aux track's controls. Holds the track through shared_ptr (the engine
// may drop it from its list at any time) and writes the track's atomics
// directly; removal is reported through onRemove.
class AuxTrackRow : public juce::Component
{
public:
    AuxTrackRow(std::shared_ptr<AudioEngine::AuxTrack> trackToUse,
                std::function<void(int)> onRemove)
        : track(std::move(trackToUse)), onRemoveTrack(std::move(onRemove))
    {
        nameLabel.setText(track->name, juce::dontSendNotification);
        nameLabel.setFont(AppFont::getFont(13.0f));
        nameLabel.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
        addAndMakeVisible(nameLabel);

        volumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        volumeSlider.setRange(0.0, 1.25, 0.01);
        volumeSlider.setValue(track->gain.load(), juce::dontSendNotification);
        volumeSlider.onValueChange = [this]()
        {
            track->gain.store(static_cast<float>(volumeSlider.getValue()));
        };
        addAndMakeVisible(volumeSlider);

        enabledToggle.setButtonText("ON");
        enabledToggle.setToggleState(track->enabled.load(),
                                     juce::dontSendNotification);
        enabledToggle.onClick = [this]()
        {
            track->enabled.store(enabledToggle.getToggleState());
        };
        addAndMakeVisible(enabledToggle);

        offsetLabel.setFont(AppFont::getFont(12.0f));
        offsetLabel.setColour(juce::Label::textColourId, APP_COLOR_TEXT_MUTED);
        offsetLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(offsetLabel);
        updateOffsetLabel();

        offsetDownButton.setButtonText("-10ms");
        offsetDownButton.onClick = [this]() { nudgeOffset(-0.01); };
        addAndMakeVisible(offsetDownButton);

        offsetUpButton.setButtonText("+10ms");
        offsetUpButton.onClick = [this]() { nudgeOffset(0.01); };
        addAndMakeVisible(offsetUpButton);

        removeButton.setButtonText(juce::String::charToString(0x00d7));
        removeButton.onClick = [this]()
        {
            if (onRemoveTrack)
                onRemoveTrack(track->id);
        };
        addAndMakeVisible(removeButton);
    }

    void paint(juce::Graphics &g) override
    {
        g.setColour(APP_COLOR_BORDER_SUBTLE);
        g.drawLine(0.0f, static_cast<float>(getHeight()) - 0.5f,
                   static_cast<float>(getWidth()),
                   static_cast<float>(getHeight()) - 0.5f);
    }

    void resized() override
    {
        auto bounds = getLocalBounds().reduced(6, 4);
        removeButton.setBounds(bounds.removeFromRight(28));
        bounds.removeFromRight(4);
        offsetUpButton.setBounds(bounds.removeFromRight(52));
        bounds.removeFromRight(2);
        offsetDownButton.setBounds(bounds.removeFromRight(52));
        bounds.removeFromRight(2);
        offsetLabel.setBounds(bounds.removeFromRight(64));
        enabledToggle.setBounds(bounds.removeFromRight(52));
        volumeSlider.setBounds(bounds.removeFromRight(140));
        bounds.removeFromRight(8);
        nameLabel.setBounds(bounds);
    }

private:
    void nudgeOffset(double deltaSeconds)
    {
        const double next = juce::jlimit(
            -2.0, 2.0, track->offsetSeconds.load() + deltaSeconds);
        track->offsetSeconds.store(next);
        updateOffsetLabel();
    }

    void updateOffsetLabel()
    {
        offsetLabel.setText(formatOffset(track->offsetSeconds.load()),
                            juce::dontSendNotification);
    }

    std::shared_ptr<AudioEngine::AuxTrack> track;
    std::function<void(int)> onRemoveTrack;

    juce::Label nameLabel;
    juce::Slider volumeSlider;
    juce::ToggleButton enabledToggle;
    juce::Label offsetLabel;
    juce::TextButton offsetDownButton;
    juce::TextButton offsetUpButton;
    juce::TextButton removeButton;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AuxTrackRow)
};
} // namespace

AuxTrackPanel::AuxTrackPanel()
{
    titleLabel.setText(TR("aux.title"), juce::dontSendNotification);
    titleLabel.setFont(AppFont::getFont(13.0f));
    titleLabel.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
    addAndMakeVisible(titleLabel);

    addButton.setButtonText(TR("aux.add"));
    addButton.onClick = [this]()
    {
        if (onAddTrackRequested)
            onAddTrackRequested();
    };
    addAndMakeVisible(addButton);

    emptyLabel.setText(TR("aux.empty"),
                       juce::dontSendNotification);
    emptyLabel.setFont(AppFont::getFont(12.0f));
    emptyLabel.setColour(juce::Label::textColourId, APP_COLOR_TEXT_MUTED);
    content.addChildComponent(emptyLabel);

    viewport.setViewedComponent(&content, false);
    viewport.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport);
}

AuxTrackPanel::~AuxTrackPanel() = default;

void AuxTrackPanel::refresh(
    std::vector<std::shared_ptr<AudioEngine::AuxTrack>> tracks)
{
    rows.clear();
    for (auto &track : tracks)
    {
        if (track == nullptr)
            continue;
        auto row = std::make_unique<AuxTrackRow>(
            track, [this](int trackId)
            {
                if (onRemoveTrackRequested)
                    onRemoveTrackRequested(trackId);
            });
        content.addAndMakeVisible(*row);
        rows.push_back(std::move(row));
    }
    emptyLabel.setVisible(rows.empty());
    layoutRows();
    repaint();
}

void AuxTrackPanel::paint(juce::Graphics &g)
{
    g.fillAll(APP_COLOR_SURFACE);
    g.setColour(APP_COLOR_BORDER);
    g.drawLine(0.0f, 0.5f, static_cast<float>(getWidth()), 0.5f);
}

void AuxTrackPanel::resized()
{
    auto bounds = getLocalBounds();
    auto header = bounds.removeFromTop(kHeaderHeight).reduced(8, 4);
    addButton.setBounds(header.removeFromRight(150));
    titleLabel.setBounds(header);
    viewport.setBounds(bounds);
    layoutRows();
}

void AuxTrackPanel::layoutRows()
{
    const int width = std::max(0, viewport.getWidth() -
                                      viewport.getScrollBarThickness());
    const int height =
        std::max(viewport.getHeight(),
                 static_cast<int>(rows.size()) * kRowHeight);
    content.setSize(width, height);
    emptyLabel.setBounds(8, 0, std::max(0, width - 16), kRowHeight);
    for (size_t i = 0; i < rows.size(); ++i)
        rows[i]->setBounds(0, static_cast<int>(i) * kRowHeight, width,
                           kRowHeight);
}
