#pragma once

#include "../PluginProcessor.h"
#include "Widgets.h"

namespace thruma::ui
{

/** The waveform of one recording with its cuts: shaded by velocity layer, left-out ones crossed. */
class SliceView : public juce::Component
{
public:
    void setSource (std::shared_ptr<MakerSource> s);
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override { hover = -1; repaint(); }
    bool keyPressed (const juce::KeyPress&) override;

    int getSelected() const { return selected; }
    void setSelected (int i) { selected = i; repaint(); }

    std::function<void (int)> onPlay;          // a cut was clicked: play it
    std::function<void (int)> onToggle;        // double-click / Delete: leave out / put back
    std::function<void (int, juce::Point<int>)> onMenu;

private:
    std::shared_ptr<MakerSource> src;
    double viewStart = 0.0, spp = 100.0;   // samples per pixel
    int selected = -1, hover = -1;
    bool fitted = false;
    double dragStartView = 0.0;
    std::vector<float> peaks;   // per pixel, rebuilt when the view changes
    double peaksStart = -1.0, peaksSpp = -1.0;
    int peaksWidth = -1;
    void fit();
    void clampView();
    int sliceAt (float x) const;
    float posToX (double pos) const { return (float) ((pos - viewStart) / spp); }
};

/** CREATE: turn recordings of single hits into samples - cut, sorted into velocity layers, saved as TDE. */
class CreatePage : public juce::Component, public juce::FileDragAndDropTarget, private juce::Timer
{
public:
    explicit CreatePage (ThrumaProcessor& p);
    ~CreatePage() override;
    void resized() override;
    void visibilityChanged() override;
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int, int) override;

private:
    ThrumaProcessor& proc;
    Panel sourcePanel { "Recordings" }, cutPanel { "Cutting" }, viewPanel, outPanel;
    juce::TextButton importBtn { "Import Audio..." }, trackBtn { "Use Track Audio" }, removeBtn { "Remove" };
    juce::ListBox list;
    struct ListModel : public juce::ListBoxModel
    {
        explicit ListModel (CreatePage& o) : owner (o) {}
        int getNumRows() override;
        void paintListBoxItem (int row, juce::Graphics&, int w, int h, bool selected) override;
        void selectedRowsChanged (int row) override;
        CreatePage& owner;
    } listModel { *this };

    juce::Label drumLabel, sensLabel, layersLabel, lengthLabel, fadeLabel;
    juce::ComboBox drumBox, layersBox;
    juce::Slider sensSlider, lengthSlider, fadeSlider;

    SliceView view;
    juce::Label summary, nameLabel, hint;
    juce::TextEditor nameEdit;
    juce::TextButton saveBtn { "Save TDE..." }, saveAllBtn { "Save All as TDE..." }, loadBtn { "Load onto Drum" };
    std::unique_ptr<juce::FileChooser> chooser;

    juce::ThreadPool worker { 1 };
    int generation = 0;

    std::shared_ptr<MakerSource> current() const;
    void select (int index);
    void addSource (std::shared_ptr<MakerSource> s);
    void importFiles (const juce::Array<juce::File>& files);
    void settingsChanged();
    void reslice (std::shared_ptr<MakerSource> s);
    void refresh();
    void toggle (int sliceIndex);
    void play (int sliceIndex);
    bool saveTde (const std::shared_ptr<MakerSource>& s, const juce::File& dest, juce::String& message);
    void loadOntoDrum();
    void timerCallback() override { refresh(); }
};

} // namespace thruma::ui
