// Tracker-style track lane: the drum's detection level over the song with the trigger threshold
// (drag it), and a MIDI velocity lane below it where the hits are edited.
#pragma once
#include "Triggers.h"

#include "../PluginProcessor.h"
#include "LookAndFeel.h"

#include <set>

namespace thruma::ui
{

class TrackerLane : public juce::Component, public juce::FileDragAndDropTarget, private juce::Timer, private juce::ScrollBar::Listener
{
public:
    explicit TrackerLane (ThrumaProcessor& p);
    ~TrackerLane() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override { if (hoverPoint >= 0 || hoverThreshold || hoverVelThr) { hoverPoint = -1; hoverThreshold = hoverVelThr = false; repaint(); } }
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    bool keyPressed (const juce::KeyPress&) override;

    void zoomToFit();

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int, int) override;
    std::function<void (const juce::File&)> onAudioFileDropped;
    std::function<void (const juce::File&)> onMidiFileDropped;
    std::function<void (const juce::String&)> onMessage;

    double xToPos (float x) const { return viewStart + (double) x * spp; }
    float posToX (double pos) const { return (float) ((pos - viewStart) / spp); }
    float pointY (float peakDb) const;   // where a trigger point of this level is drawn

private:
    void timerCallback() override;
    void scrollBarMoved (juce::ScrollBar*, double start) override;

    juce::Rectangle<int> audioArea() const;
    juce::Rectangle<int> midiArea() const;
    float dbToY (float db) const;
    float yToDb (float y) const;
    float velToY (float v) const;
    int hitTestBar (juce::Point<float> p, bool& onTop) const;
    const std::vector<Trigger>& shown() const { return editing ? working : proc.getTriggers().getAll(); }
    void updateScrollBar();
    void setThresholdDb (float db);
    void deleteSelection();
    int64_t historyStart() const;
    int64_t historyEnd() const;

    ThrumaProcessor& proc;
    juce::ScrollBar hScroll { false };
    juce::Slider zoom;
    void zoomChanged();
    void syncZoomSlider();
    double fitSpp() const;
    double viewStart = 0.0, spp = 400.0;
    bool initialised = false;
    juce::uint32 lastInteractionMs = 0;

    std::set<uint32_t> selected;
    enum class Drag { None, Move, Velocity, Threshold, VelThreshold, Rubber } drag = Drag::None;
    std::vector<Trigger> working, original;
    bool editing = false, changed = false;
    double dragStartPos = 0.0;
    juce::Rectangle<float> rubber;
    bool hoverThreshold = false, hoverVelThr = false;
    int minVelocity() const;                       // velocity threshold, MIDI 0-127
    bool overVelThreshold (juce::Point<float> p) const;
    bool isMuted (const Trigger& t) const { return velocityToMidi (t.velocity) < minVelocity(); }

    // trigger points: possible hits that were not used (dim dots) - hover explains why, click adds the note
    int hoverPoint = -1;
    int hitTestPoint (juce::Point<float> p) const;
    bool hasNoteNear (int64_t pos) const;
    void addPointAsNote (int index);
};

} // namespace thruma::ui
