// MIXER: a channel strip per drum and pad - volume, pan, mute, solo and a level meter -
// and one per extra mic of a drum (room, overheads...) right after it.
#pragma once

#include "../PluginProcessor.h"
#include "Widgets.h"

namespace thruma::ui
{

class MixerStrip : public juce::Component
{
public:
    /** mic 0: the drum / pad itself (its controls act on all its mics); KitManager::kMainMicStrip: its main mic;
        mic k: its extra mic k. */
    MixerStrip (ThrumaProcessor& p, int slot, int mic = 0);
    void paint (juce::Graphics&) override;
    void resized() override;
    void refresh();                 // from the kit model
    void refreshMix();              // only the volume / pan / mute / solo (a group member moved)
    void refreshGroups();           // the group list or this strip's group changed
    void tick (float peak, float hit);
    std::function<void()> onGroupMoved, onGroupsChanged, onExpand;
    int getSlot() const { return slot; }
    int getMic() const { return mic; }

private:
    void push();
    ThrumaProcessor& proc;
    const int slot, mic;
    juce::Label name;
    juce::Slider pan { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Slider fader { juce::Slider::LinearVertical, juce::Slider::NoTextBox };
    juce::TextButton mute { "M" }, solo { "S" };
    juce::Label panValue, dbValue;   // click to type
    juce::ComboBox output, groupBox;
    juce::TextButton expandBtn;     // drum strips with mics: show / hide them
    std::vector<int> groupIds;      // combo item k + 2 -> group id
    juce::Colour groupColour;
public:
    void refreshOutputs();   // the host may have turned extra outputs on / off
private:
    float meter = 0.0f, hitGlow = 0.0f;
    bool hasSamples = false;
};

class MixerPage : public juce::Component, private juce::Timer
{
public:
    void rebuild();
    explicit MixerPage (ThrumaProcessor& p);
    void resized() override;
    void paint (juce::Graphics&) override;
    void refresh();                 // the kit changed (new pads, names, samples)

private:
    void timerCallback() override;
    ThrumaProcessor& proc;
    juce::Viewport viewport;
    juce::Component holder;
    juce::OwnedArray<MixerStrip> strips;
    juce::TextButton resetBtn { "Reset Mixer" }, addGroupBtn { "+ Group" };
    juce::Label groupsLabel;
    juce::OwnedArray<juce::TextButton> groupBtns;
    void rebuildGroupBar();
    void groupsChanged();           // refresh the bar and every strip's group box
    std::unique_ptr<juce::AlertWindow> renameWindow;
    std::array<uint32_t, kNumKitSlots> seen {};
    int layoutCheck = 0;
    juce::String shownLayout;   // pads and mics shown (rebuild when it changes)
    juce::String currentLayout() const;
};

} // namespace thruma::ui
