#pragma once

#include "PluginProcessor.h"
#include "UI/DebleedPage.h"
#include "UI/LookAndFeel.h"
#include "UI/ReplacePage.h"
#include "UI/SamplesPage.h"
#include "UI/PlayerPage.h"
#include "UI/MixerPage.h"
#include "UI/CreatePage.h"

namespace thruma
{

/** Shown over the whole window while samples load. */
class LoadingOverlay : public juce::Component
{
public:
    explicit LoadingOverlay (ThrumaProcessor& p) : proc (p) {}
    void paint (juce::Graphics&) override;
private:
    ThrumaProcessor& proc;
    float spin = 0.0f;
};

class ThrumaEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit ThrumaEditor (ThrumaProcessor&);
    ~ThrumaEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void showTab (int index);

    ThrumaProcessor& proc;
    ui::ThrumaLookAndFeel lnf;
    juce::TooltipWindow tooltips { this, 700 };

    static constexpr int kHeaderH = 64;
    static constexpr int kNumTabs = 6;     // index: 0 DEBLEED, 1 REPLACE, 2 SAMPLES, 3 PLAYER, 4 MIXER, 5 CREATE (saved in projects)
    std::array<juce::TextButton, kNumTabs> tabs;
    ui::PlayerPage playerPage;
    ui::MixerPage mixerPage;
    ui::CreatePage createPage;
    ui::ReplacePage replacePage;
    ui::DebleedPage debleedPage;
    ui::SamplesPage samplesPage;
    ui::LevelMeter inMeter, outMeter;
    ui::HitLed hitLed;
    juce::Label latencyLabel;
    juce::Image logo;
    LoadingOverlay loading { proc };
    juce::uint32 loadingSince = 0;
    int lastHits = 0;
    int currentTab = 0;
};

} // namespace thruma
