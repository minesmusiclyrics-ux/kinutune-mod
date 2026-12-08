// Kinu Tune - Copyright (C) 2026 Keinoaza
// Part of Kinu Tune, a modified version of PitchNet. Licensed under the GNU
// Affero General Public License, version 3. See LICENSE and MODIFICATIONS.md.
#include "VocalTrackPanel.h"
#include "../Utils/Localization.h"
#include "../Utils/UI/Theme.h"
#include "Components/AppFont.h"
#include <cmath>

namespace
{
constexpr int kRowHeight = 36;
constexpr int kHeaderHeight = 30;
constexpr int kSwatchSize = 16;

juce::String formatVolumeDb(float volumeDb)
{
    const auto text = juce::String(volumeDb, 1);
    return (volumeDb > 0.0f ? "+" + text : text) + " dB";
}

// One vocal track's row. Holds only display data (index + RowData); every
// change is reported to the owner through the panel-level callbacks, so the
// row never touches a Project or the engine itself.
class VocalTrackRow : public juce::Component
{
public:
    VocalTrackRow(int indexToUse, VocalTrackPanel::RowData data,
                  VocalTrackPanel &ownerPanel)
        : index(indexToUse), data(std::move(data)), owner(ownerPanel)
    {
        nameLabel.setText(this->data.name, juce::dontSendNotification);
        auto nameFont = AppFont::getFont(13.0f);
        if (this->data.active)
            nameFont = nameFont.boldened();
        nameLabel.setFont(nameFont);
        nameLabel.setColour(juce::Label::textColourId,
                            APP_COLOR_TEXT_PRIMARY);
        nameLabel.setInterceptsMouseClicks(false, false);
        addAndMakeVisible(nameLabel);

        volumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        volumeSlider.setRange(-24.0, 6.0, 0.1);
        volumeSlider.setValue(this->data.volumeDb,
                              juce::dontSendNotification);
        volumeSlider.onValueChange = [this]()
        {
            const float volumeDb =
                static_cast<float>(volumeSlider.getValue());
            updateVolumeLabel(volumeDb);
            if (owner.onVolumeChanged)
                owner.onVolumeChanged(index, volumeDb);
        };
        addAndMakeVisible(volumeSlider);

        volumeLabel.setFont(AppFont::getFont(12.0f));
        volumeLabel.setColour(juce::Label::textColourId,
                              APP_COLOR_TEXT_MUTED);
        volumeLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(volumeLabel);
        updateVolumeLabel(this->data.volumeDb);

        enabledToggle.setButtonText("ON");
        enabledToggle.setToggleState(this->data.enabled,
                                     juce::dontSendNotification);
        // The active track plays through the main waveform and has no
        // playback source to mute; its toggle would lie, so it is disabled.
        enabledToggle.setEnabled(!this->data.active);
        enabledToggle.onClick = [this]()
        {
            if (owner.onEnabledChanged)
                owner.onEnabledChanged(index,
                                       enabledToggle.getToggleState());
        };
        addAndMakeVisible(enabledToggle);

        removeButton.setButtonText(juce::String::charToString(0x00d7));
        removeButton.onClick = [this]()
        {
            if (owner.onRemoveTrackRequested)
                owner.onRemoveTrackRequested(index);
        };
        addAndMakeVisible(removeButton);
    }

    void paint(juce::Graphics &g) override
    {
        if (data.active)
        {
            g.setColour(data.colour.withAlpha(0.14f));
            g.fillRect(getLocalBounds());
        }

        // Colour swatch: the track's identity colour, ringed when active.
        const auto swatch = getSwatchBounds().toFloat();
        g.setColour(data.colour);
        g.fillRoundedRectangle(swatch, 3.0f);
        if (data.active)
        {
            g.setColour(APP_COLOR_TEXT_PRIMARY);
            g.drawRoundedRectangle(swatch, 3.0f, 1.5f);
        }

        g.setColour(APP_COLOR_BORDER_SUBTLE);
        g.drawLine(0.0f, static_cast<float>(getHeight()) - 0.5f,
                   static_cast<float>(getWidth()),
                   static_cast<float>(getHeight()) - 0.5f);
    }

    void mouseDown(const juce::MouseEvent &event) override
    {
        // Clicking the swatch or the name selects the track explicitly;
        // clicks elsewhere (sliders, toggles) keep their own behaviour
        // because those children consume them before they reach the row.
        if (getSwatchBounds().contains(event.getPosition()) ||
            nameLabel.getBounds().contains(event.getPosition()))
        {
            if (owner.onTrackSelected)
                owner.onTrackSelected(index);
        }
    }

    void resized() override
    {
        auto bounds = getLocalBounds().reduced(6, 4);
        bounds.removeFromLeft(kSwatchSize + 8); // swatch is painted, not a child
        removeButton.setBounds(bounds.removeFromRight(28));
        bounds.removeFromRight(4);
        enabledToggle.setBounds(bounds.removeFromRight(52));
        volumeLabel.setBounds(bounds.removeFromRight(64));
        bounds.removeFromRight(2);
        volumeSlider.setBounds(bounds.removeFromRight(140));
        bounds.removeFromRight(8);
        nameLabel.setBounds(bounds);
    }

private:
    juce::Rectangle<int> getSwatchBounds() const
    {
        return juce::Rectangle<int>(6, (getHeight() - kSwatchSize) / 2,
                                    kSwatchSize, kSwatchSize);
    }

    void updateVolumeLabel(float volumeDb)
    {
        volumeLabel.setText(formatVolumeDb(volumeDb),
                            juce::dontSendNotification);
    }

    int index;
    VocalTrackPanel::RowData data;
    VocalTrackPanel &owner;

    juce::Label nameLabel;
    juce::Slider volumeSlider;
    juce::Label volumeLabel;
    juce::ToggleButton enabledToggle;
    juce::TextButton removeButton;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VocalTrackRow)
};
} // namespace

VocalTrackPanel::VocalTrackPanel()
{
    titleLabel.setText(TR("vt.title"), juce::dontSendNotification);
    titleLabel.setFont(AppFont::getFont(13.0f));
    titleLabel.setColour(juce::Label::textColourId, APP_COLOR_TEXT_PRIMARY);
    addAndMakeVisible(titleLabel);

    addButton.setButtonText(TR("vt.add"));
    addButton.onClick = [this]()
    {
        if (onAddTrackRequested)
            onAddTrackRequested();
    };
    addAndMakeVisible(addButton);

    emptyLabel.setText(TR("vt.empty"), juce::dontSendNotification);
    emptyLabel.setFont(AppFont::getFont(12.0f));
    emptyLabel.setColour(juce::Label::textColourId, APP_COLOR_TEXT_MUTED);
    content.addChildComponent(emptyLabel);

    viewport.setViewedComponent(&content, false);
    viewport.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport);
}

VocalTrackPanel::~VocalTrackPanel() = default;

void VocalTrackPanel::refresh(std::vector<RowData> tracks)
{
    rows.clear();
    for (size_t i = 0; i < tracks.size(); ++i)
    {
        auto row = std::make_unique<VocalTrackRow>(
            static_cast<int>(i), std::move(tracks[i]), *this);
        content.addAndMakeVisible(*row);
        rows.push_back(std::move(row));
    }
    emptyLabel.setVisible(rows.empty());
    layoutRows();
    repaint();
}

void VocalTrackPanel::paint(juce::Graphics &g)
{
    g.fillAll(APP_COLOR_SURFACE);
    g.setColour(APP_COLOR_BORDER);
    g.drawLine(0.0f, 0.5f, static_cast<float>(getWidth()), 0.5f);
}

void VocalTrackPanel::resized()
{
    auto bounds = getLocalBounds();
    auto header = bounds.removeFromTop(kHeaderHeight).reduced(8, 4);
    addButton.setBounds(header.removeFromRight(150));
    titleLabel.setBounds(header);
    viewport.setBounds(bounds);
    layoutRows();
}

void VocalTrackPanel::layoutRows()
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
