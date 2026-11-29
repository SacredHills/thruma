#include "CreatePage.h"

namespace thruma::ui
{

//==============================================================================
// SliceView

void SliceView::setSource (std::shared_ptr<MakerSource> s)
{
    if (s != src) { src = std::move (s); selected = hover = -1; fitted = false; }
    peaksStart = -1.0;
    repaint();
}

void SliceView::fit()
{
    if (src == nullptr || src->length() == 0 || getWidth() <= 0) return;
    viewStart = 0.0;
    spp = (double) src->length() / (double) getWidth();
}

void SliceView::clampView()
{
    if (src == nullptr || getWidth() <= 0) return;
    const double len = (double) src->length();
    spp = juce::jlimit (0.5, std::max (0.5, len / (double) getWidth()), spp);
    viewStart = juce::jlimit (0.0, std::max (0.0, len - spp * getWidth()), viewStart);
}

int SliceView::sliceAt (float x) const
{
    if (src == nullptr) return -1;
    const double pos = viewStart + x * spp;
    for (size_t i = 0; i < src->slices.size(); ++i)
        if (pos >= (double) src->slices[i].start && pos < (double) src->slices[i].end) return (int) i;
    return -1;
}

void SliceView::paint (juce::Graphics& g)
{
    auto r = getLocalBounds();
    g.setColour (colours::background.darker (0.3f));
    g.fillRect (r);
    if (src == nullptr || src->length() == 0)
    {
        g.setColour (colours::textDim);
        g.setFont (juce::FontOptions (15.0f));
        g.drawFittedText ("Import a recording of single hits of one drum (or use the track audio),\n"
                          "and Thruma cuts out every hit, sorts them into velocity layers and saves them as a TDE.",
                          r.reduced (20), juce::Justification::centred, 3);
        return;
    }
    const int w = getWidth();
    if (! fitted && w > 0) { fit(); fitted = true; }
    if (peaksStart != viewStart || peaksSpp != spp || peaksWidth != w)
    {
        // waveform: the loudest sample under each pixel, of any channel
        peaks.assign ((size_t) w, 0.0f);
        const auto len = src->length();
        for (int x = 0; x < w; ++x)
        {
            const auto a = (int64_t) (viewStart + x * spp), b = std::min<int64_t> (len, (int64_t) (viewStart + (x + 1) * spp) + 1);
            float m = 0.0f;
            const int64_t step = std::max<int64_t> (1, (b - a) / 64);   // enough to see the shape when zoomed out
            for (auto& ch : src->audio) for (int64_t i = std::max<int64_t> (0, a); i < b; i += step) m = std::max (m, std::abs (ch[(size_t) i]));
            peaks[(size_t) x] = m;
        }
        peaksStart = viewStart; peaksSpp = spp; peaksWidth = w;
    }

    const float mid = (float) r.getCentreY(), half = r.getHeight() * 0.45f;
    // cuts, behind the waveform: the louder the layer, the brighter
    const int nl = std::max (1, src->numLayers);
    g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
    for (size_t i = 0; i < src->slices.size(); ++i)
    {
        const auto& s = src->slices[i];
        const float x0 = posToX ((double) s.start), x1 = posToX ((double) s.end);
        if (x1 < 0.0f || x0 > (float) w) continue;
        const auto area = juce::Rectangle<float> (x0, 0.0f, std::max (1.0f, x1 - x0), (float) getHeight());
        if (s.include && s.layer >= 0)
        {
            const float t = nl > 1 ? (float) s.layer / (float) (nl - 1) : 1.0f;
            g.setColour (juce::Colour::fromHSV (0.0f, 0.0f, 0.35f + 0.55f * t, 1.0f).withAlpha (0.22f));
            g.fillRect (area);
            if (area.getWidth() > 22.0f)
            {
                g.setColour (colours::text.withAlpha (0.85f));
                g.drawText ("V" + juce::String (s.layer + 1), area.withHeight (16.0f).translated (3.0f, 2.0f), juce::Justification::topLeft);
            }
        }
        else
        {
            g.setColour (colours::hit.withAlpha (0.28f));
            g.fillRect (area);
            g.setColour (colours::hit.withAlpha (0.9f));
            g.drawLine (x0, 4.0f, x1, (float) getHeight() - 4.0f, 1.5f);
            g.drawLine (x0, (float) getHeight() - 4.0f, x1, 4.0f, 1.5f);
        }
        // attack and end
        g.setColour (colours::text.withAlpha (0.8f));
        g.drawVerticalLine ((int) posToX ((double) s.onset), 0.0f, (float) getHeight());
        g.setColour (s.cutShort ? colours::pointBelow : colours::textDim);
        g.drawVerticalLine ((int) x1, 0.0f, (float) getHeight());
        if ((int) i == selected || (int) i == hover)
        {
            g.setColour ((int) i == selected ? colours::accent : colours::text.withAlpha (0.5f));
            g.drawRect (area.reduced (0.5f), (int) i == selected ? 2.0f : 1.0f);
        }
    }
    g.setColour (colours::text.withAlpha (0.75f));
    for (int x = 0; x < w; ++x)
    {
        const float h = std::min (1.0f, peaks[(size_t) x]) * half;
        g.drawVerticalLine (x, mid - h, mid + h + 1.0f);
    }
}

void SliceView::mouseMove (const juce::MouseEvent& e)
{
    const int h = sliceAt (e.position.x);
    if (h != hover) { hover = h; repaint(); }
    setMouseCursor (h >= 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::DraggingHandCursor);
}

void SliceView::mouseDown (const juce::MouseEvent& e)
{
    grabKeyboardFocus();
    dragStartView = viewStart;
    const int i = sliceAt (e.position.x);
    if (e.mods.isPopupMenu()) { if (i >= 0) { selected = i; repaint(); if (onMenu) onMenu (i, e.getScreenPosition()); } return; }
    if (i >= 0) { selected = i; repaint(); if (onPlay) onPlay (i); }
}

void SliceView::mouseDrag (const juce::MouseEvent& e)
{
    viewStart = dragStartView - e.getDistanceFromDragStartX() * spp;   // drag to scroll
    clampView();
    repaint();
}

void SliceView::mouseDoubleClick (const juce::MouseEvent& e)
{
    const int i = sliceAt (e.position.x);
    if (i >= 0 && onToggle) onToggle (i);
}

void SliceView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& d)
{
    if (src == nullptr) return;
    if (e.mods.isShiftDown()) { viewStart -= (d.deltaY + d.deltaX) * 300.0 * spp; clampView(); repaint(); return; }
    const double at = viewStart + e.position.x * spp;   // zoom around the mouse
    spp *= std::pow (0.8, d.deltaY * 4.0);
    clampView();
    viewStart = at - e.position.x * spp;
    clampView();
    repaint();
}

bool SliceView::keyPressed (const juce::KeyPress& k)
{
    if (src == nullptr || selected < 0) return false;
    if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey || k.getTextCharacter() == 'x')
    {
        if (onToggle) onToggle (selected);
        return true;
    }
    if (k == juce::KeyPress::spaceKey) { if (onPlay) onPlay (selected); return true; }
    if (k == juce::KeyPress::rightKey || k == juce::KeyPress::leftKey)
    {
        selected = juce::jlimit (0, (int) src->slices.size() - 1, selected + (k == juce::KeyPress::rightKey ? 1 : -1));
        const auto& s = src->slices[(size_t) selected];
        if (posToX ((double) s.start) < 0.0f || posToX ((double) s.end) > (float) getWidth())
        {
            viewStart = (double) s.start - 0.3 * getWidth() * spp;
            clampView();
        }
        repaint();
        if (onPlay) onPlay (selected);
        return true;
    }
    return false;
}

//==============================================================================
// CreatePage

int CreatePage::ListModel::getNumRows() { return (int) owner.proc.makerSources.size(); }

void CreatePage::ListModel::paintListBoxItem (int row, juce::Graphics& g, int w, int h, bool sel)
{
    if (row < 0 || row >= (int) owner.proc.makerSources.size()) return;
    const auto& s = *owner.proc.makerSources[(size_t) row];
    if (sel) { g.setColour (colours::accent.withAlpha (0.25f)); g.fillRect (0, 0, w, h); }
    int kept = 0;
    for (auto& sl : s.slices) kept += sl.include ? 1 : 0;
    g.setColour (colours::text);
    g.setFont (juce::FontOptions (13.0f));
    g.drawText (s.name, 6, 0, w - 60, h, juce::Justification::centredLeft, true);
    g.setColour (colours::textDim);
    g.setFont (juce::FontOptions (11.0f));
    g.drawText (juce::String (kept) + " hits", w - 58, 0, 52, h, juce::Justification::centredRight);
}

void CreatePage::ListModel::selectedRowsChanged (int row) { owner.select (row); }

CreatePage::CreatePage (ThrumaProcessor& p) : proc (p)
{
    for (auto* c : std::initializer_list<juce::Component*> { &sourcePanel, &cutPanel, &viewPanel, &outPanel }) addAndMakeVisible (c);

    importBtn.setTooltip ("Recordings of single hits of one drum (WAV, AIFF, FLAC...). Each file becomes its own TDE.");
    trackBtn.setTooltip ("Cut the track audio Thruma has heard, imported or analysed (the waveform on REPLACE): "
                         "put Thruma on the track with your recorded hits and play it (or Analyze in RAVENYR).");
    removeBtn.setTooltip ("Remove the selected recording from this list (files are not touched).");
    importBtn.onClick = [this]
    {
        juce::Component::SafePointer<CreatePage> safe (this);
        chooser = std::make_unique<juce::FileChooser> ("Recordings of single hits", juce::File(), proc.getKitManager().getFormatManager().getWildcardForAllFormats());
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectMultipleItems,
                              [safe] (const juce::FileChooser& fc) { if (safe != nullptr && ! fc.getResults().isEmpty()) safe->importFiles (fc.getResults()); });
    };
    trackBtn.onClick = [this]
    {
        auto s = std::make_shared<MakerSource>();
        if (! proc.getTrackAudio (*s))
        {
            hint.setText ("No track audio yet: put Thruma on the track with your hits and play it (or use Analyze on REPLACE).", juce::dontSendNotification);
            return;
        }
        addSource (s);
    };
    removeBtn.onClick = [this]
    {
        const int i = proc.makerSelected;
        if (i < 0 || i >= (int) proc.makerSources.size()) return;
        proc.makerSources.erase (proc.makerSources.begin() + i);
        list.updateContent();
        select (std::min (i, (int) proc.makerSources.size() - 1));
    };
    list.setModel (&listModel);
    list.setRowHeight (24);
    list.setColour (juce::ListBox::backgroundColourId, colours::background.darker (0.2f));
    for (auto* c : std::initializer_list<juce::Component*> { &importBtn, &trackBtn, &removeBtn, &list }) addAndMakeVisible (c);

    // cutting settings (the page's own, kept by the plugin while it is open)
    auto label = [this] (juce::Label& l, const juce::String& t)
    {
        l.setText (t, juce::dontSendNotification);
        l.setColour (juce::Label::textColourId, colours::textDim);
        addAndMakeVisible (l);
    };
    label (drumLabel, "Drum");
    label (sensLabel, "Sensitivity");
    label (layersLabel, "Velocity layers");
    label (lengthLabel, "Longest sample");
    label (fadeLabel, "Fade out");
    for (int row = 0; row < kNumInstruments; ++row)
        drumBox.addItem (getInstrumentName ((Instrument) slotForRow (row)), slotForRow (row) + 1);
    drumBox.setTooltip ("Which drum the recording is: used to find its hits, and the drum it loads onto / is saved as.");
    layersBox.addItem ("Auto (by loudness)", 1);
    for (int n = 1; n <= 16; ++n) layersBox.addItem (juce::String (n), n + 1);
    layersBox.setTooltip ("Auto: hits of about the same loudness share a layer (as round robins). A number: that many layers, "
                          "with the same number of hits in each.");
    auto slider = [this] (juce::Slider& s, double lo, double hi, double step, const juce::String& suffix, const juce::String& tip)
    {
        s.setSliderStyle (juce::Slider::LinearHorizontal);
        s.setTextBoxStyle (juce::Slider::TextBoxRight, false, 64, 20);
        s.setRange (lo, hi, step);
        s.setTextValueSuffix (suffix);
        s.setTooltip (tip);
        s.onDragEnd = [this] { settingsChanged(); };
        s.onValueChange = [this, &s] { if (! s.isMouseButtonDown()) settingsChanged(); };
        addAndMakeVisible (s);
    };
    slider (sensSlider, 0, 100, 1, " %", "How quiet a hit can be and still be cut out.");
    slider (lengthSlider, 100, 6000, 10, " ms", "Samples end when the hit has rung out (or the next hit starts), at most this long.");
    slider (fadeSlider, 0, 200, 1, " ms", "A short fade at the end of every sample, so none ends with a click.");
    const auto& st = proc.makerSettings;
    drumBox.setSelectedId ((int) st.instrument + 1, juce::dontSendNotification);
    layersBox.setSelectedId (st.layers <= 0 ? 1 : st.layers + 1, juce::dontSendNotification);
    sensSlider.setValue (st.sensitivity * 100.0, juce::dontSendNotification);
    lengthSlider.setValue (st.maxLengthMs, juce::dontSendNotification);
    fadeSlider.setValue (st.fadeOutMs, juce::dontSendNotification);
    drumBox.onChange = [this] { settingsChanged(); };
    layersBox.onChange = [this] { settingsChanged(); };
    addAndMakeVisible (drumBox);
    addAndMakeVisible (layersBox);

    addAndMakeVisible (view);
    view.onPlay = [this] (int i) { play (i); };
    view.onToggle = [this] (int i) { toggle (i); };
    view.onMenu = [this] (int i, juce::Point<int>)
    {
        auto s = current();
        if (s == nullptr || i < 0 || i >= (int) s->slices.size()) return;
        juce::PopupMenu m;
        m.addItem (1, "Play");
        m.addItem (2, s->slices[(size_t) i].include ? "Leave out" : "Put back");
        juce::Component::SafePointer<CreatePage> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options(), [safe, i] (int r)
        {
            if (safe == nullptr) return;
            if (r == 1) safe->play (i);
            if (r == 2) safe->toggle (i);
        });
    };

    summary.setColour (juce::Label::textColourId, colours::text);
    summary.setFont (juce::FontOptions (14.0f));
    hint.setColour (juce::Label::textColourId, colours::textDim);
    hint.setText ("Click a cut to hear it. Double-click (or Delete) to leave it out / put it back. Scroll to zoom, drag to move.",
                  juce::dontSendNotification);
    label (nameLabel, "Name");
    nameEdit.setTooltip ("Name of the TDE (and its samples).");
    nameEdit.onTextChange = [this] { if (auto s = current()) { s->name = nameEdit.getText().trim(); list.repaint(); } };
    saveBtn.setTooltip ("Save the kept hits of this recording as one TDE: all its velocity layers and round robins in one file.");
    saveAllBtn.setTooltip ("Save every recording in the list as its own TDE, into one folder.");
    loadBtn.setTooltip ("Put the kept hits straight onto the drum chosen above (its MIDI note and mixer settings stay).");
    saveBtn.onClick = [this]
    {
        auto s = current();
        if (s == nullptr) return;
        juce::Component::SafePointer<CreatePage> safe (this);
        const auto start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Thruma")
                               .getChildFile (juce::File::createLegalFileName (s->name) + ".tde");
        chooser = std::make_unique<juce::FileChooser> ("Save TDE", start, "*.tde");
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [safe, s] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File()) return;
            juce::String msg;
            safe->saveTde (s, fc.getResult().withFileExtension ("tde"), msg);
            safe->hint.setText (msg, juce::dontSendNotification);
        });
    };
    saveAllBtn.onClick = [this]
    {
        if (proc.makerSources.empty()) return;
        juce::Component::SafePointer<CreatePage> safe (this);
        chooser = std::make_unique<juce::FileChooser> ("Folder for the TDE files",
                                                       juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Thruma"));
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File()) return;
            auto folder = fc.getResult();
            if (folder.existsAsFile()) folder = folder.getParentDirectory();
            int ok = 0;
            juce::String last;
            for (auto& s : safe->proc.makerSources)
                if (safe->saveTde (s, folder.getChildFile (juce::File::createLegalFileName (s->name) + ".tde"), last)) ++ok;
            safe->hint.setText ("Saved " + juce::String (ok) + " of " + juce::String ((int) safe->proc.makerSources.size()) + " TDE files to "
                                    + folder.getFileName() + (ok < (int) safe->proc.makerSources.size() ? " (" + last + ")" : juce::String()),
                                juce::dontSendNotification);
        });
    };
    loadBtn.onClick = [this] { loadOntoDrum(); };
    for (auto* c : std::initializer_list<juce::Component*> { &summary, &hint, &nameEdit, &saveBtn, &saveAllBtn, &loadBtn }) addAndMakeVisible (c);

    list.updateContent();
    select (juce::jlimit (-1, (int) proc.makerSources.size() - 1, proc.makerSelected));
    startTimerHz (4);
}

CreatePage::~CreatePage()
{
    ++generation;
    worker.removeAllJobs (true, 2000);
}

void CreatePage::visibilityChanged()
{
    // the recordings live in the plugin: pick up whatever is there (also after the window was closed)
    if (isVisible()) { list.updateContent(); select (juce::jlimit (-1, (int) proc.makerSources.size() - 1, proc.makerSelected)); }
}

std::shared_ptr<MakerSource> CreatePage::current() const
{
    const int i = proc.makerSelected;
    return i >= 0 && i < (int) proc.makerSources.size() ? proc.makerSources[(size_t) i] : nullptr;
}

void CreatePage::select (int index)
{
    proc.makerSelected = index;
    if (list.getSelectedRow() != index) list.selectRow (index, true, true);
    auto s = current();
    view.setSource (s);
    nameEdit.setText (s != nullptr ? s->name : juce::String(), juce::dontSendNotification);
    refresh();
}

void CreatePage::addSource (std::shared_ptr<MakerSource> s)
{
    proc.makerSources.push_back (s);
    list.updateContent();
    select ((int) proc.makerSources.size() - 1);
    reslice (s);
}

void CreatePage::importFiles (const juce::Array<juce::File>& files)
{
    juce::String err;
    int added = 0;
    for (auto& f : files)
    {
        if (! KitManager::isAudioFile (f)) continue;
        auto s = std::make_shared<MakerSource>();
        if (SampleMaker::load (proc.getKitManager().getFormatManager(), f, *s, err)) { addSource (s); ++added; }
    }
    if (added == 0 && err.isNotEmpty()) hint.setText (err, juce::dontSendNotification);
}

bool CreatePage::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (auto& f : files) if (KitManager::isAudioFile (juce::File (f))) return true;
    return false;
}

void CreatePage::filesDropped (const juce::StringArray& files, int, int)
{
    juce::Array<juce::File> fs;
    for (auto& f : files) fs.add (juce::File (f));
    importFiles (fs);
}

void CreatePage::settingsChanged()
{
    auto& st = proc.makerSettings;
    const auto old = st;
    st.instrument = (Instrument) juce::jlimit (0, kNumInstruments - 1, drumBox.getSelectedId() - 1);
    st.layers = layersBox.getSelectedId() <= 1 ? 0 : layersBox.getSelectedId() - 1;
    st.sensitivity = (float) sensSlider.getValue() * 0.01f;
    st.maxLengthMs = (float) lengthSlider.getValue();
    st.fadeOutMs = (float) fadeSlider.getValue();
    loadBtn.setButtonText ("Load onto " + juce::String (getInstrumentName (st.instrument)));
    const bool recut = old.instrument != st.instrument || old.sensitivity != st.sensitivity || old.maxLengthMs != st.maxLengthMs;
    for (auto& s : proc.makerSources)
    {
        if (recut) reslice (s);
        else { s->numLayers = assignLayers (s->slices, st); }
    }
    refresh();
}

void CreatePage::reslice (std::shared_ptr<MakerSource> s)
{
    const auto st = proc.makerSettings;
    const int gen = ++generation;
    juce::Component::SafePointer<CreatePage> safe (this);
    hint.setText ("Cutting " + s->name + "...", juce::dontSendNotification);
    worker.addJob ([s, st, gen, safe]
    {
        auto slices = std::make_shared<std::vector<Slice>> (findSlices (s->audio, s->sampleRate, st));   // the audio never changes
        juce::MessageManager::callAsync ([s, st, gen, safe, slices]
        {
            if (safe == nullptr) return;
            // keep the user's left-out hits where a cut is still found at about the same place
            const auto near = (int64_t) (0.005 * s->sampleRate);
            for (auto& n : *slices)
                for (auto& o : s->slices)
                    if (! o.include && std::llabs (o.onset - n.onset) <= near) n.include = false;
            s->slices = std::move (*slices);
            s->numLayers = assignLayers (s->slices, safe->proc.makerSettings);
            if (gen == safe->generation)
                safe->hint.setText ("Click a cut to hear it. Double-click (or Delete) to leave it out / put it back. Scroll to zoom, drag to move.",
                                    juce::dontSendNotification);
            safe->list.repaint();
            safe->view.setSource (safe->current());
            safe->refresh();
        });
    });
}

void CreatePage::refresh()
{
    auto s = current();
    const bool has = s != nullptr;
    for (auto* b : { &saveBtn, &loadBtn, &removeBtn }) b->setEnabled (has);
    saveAllBtn.setEnabled (! proc.makerSources.empty());
    nameEdit.setEnabled (has);
    if (! has) { summary.setText ("No recording selected.", juce::dontSendNotification); return; }
    int kept = 0, shortCut = 0;
    std::vector<int> per ((size_t) std::max (1, s->numLayers), 0);
    for (auto& sl : s->slices)
    {
        if (! sl.include) continue;
        ++kept;
        shortCut += sl.cutShort ? 1 : 0;
        if (sl.layer >= 0 && sl.layer < (int) per.size()) ++per[(size_t) sl.layer];
    }
    juce::String t;
    t << (int) s->slices.size() << " hits found, " << kept << " kept -> " << s->numLayers << " velocity layer" << (s->numLayers == 1 ? "" : "s");
    if (s->numLayers > 0)
    {
        t << " (round robins:";
        for (auto c : per) t << " " << c;
        t << ")";
    }
    if (shortCut > 0) t << ", " << shortCut << " cut short by the next hit";
    summary.setText (t, juce::dontSendNotification);
    loadBtn.setButtonText ("Load onto " + juce::String (getInstrumentName (proc.makerSettings.instrument)));
}

void CreatePage::toggle (int i)
{
    auto s = current();
    if (s == nullptr || i < 0 || i >= (int) s->slices.size()) return;
    s->slices[(size_t) i].include = ! s->slices[(size_t) i].include;
    s->numLayers = assignLayers (s->slices, proc.makerSettings);
    view.repaint();
    list.repaint();
    refresh();
}

void CreatePage::play (int i)
{
    auto s = current();
    if (s == nullptr || i < 0 || i >= (int) s->slices.size()) return;
    proc.previewAudio (cutSlice (s->audio, s->slices[(size_t) i], s->sampleRate, proc.makerSettings), s->sampleRate);
}

bool CreatePage::saveTde (const std::shared_ptr<MakerSource>& s, const juce::File& dest, juce::String& message)
{
    juce::String err;
    auto model = SampleMaker::writeSamples (*s, proc.makerSettings, SampleMaker::folderFor (s->name), err);
    if (model.isEmpty()) { message = s->name + ": " + (err.isNotEmpty() ? err : juce::String ("nothing to save")); return false; }
    if (! proc.getKitManager().saveModelTde (model, getInstrumentName (proc.makerSettings.instrument), s->name, dest, err))
    {
        message = s->name + ": " + err;
        return false;
    }
    int files = 0;
    for (auto& l : model.layers) files += l.files.size();
    message = "Saved " + dest.getFileName() + ": " + juce::String (files) + " samples in " + juce::String ((int) model.layers.size()) + " velocity layers.";
    return true;
}

void CreatePage::loadOntoDrum()
{
    auto s = current();
    if (s == nullptr) return;
    juce::String err;
    auto model = SampleMaker::writeSamples (*s, proc.makerSettings, SampleMaker::folderFor (s->name), err);
    if (model.isEmpty()) { hint.setText (err.isNotEmpty() ? err : juce::String ("Nothing to load."), juce::dontSendNotification); return; }
    const int slot = (int) proc.makerSettings.instrument;
    const auto layers = model.layers;
    const auto name = s->name;
    juce::Component::SafePointer<CreatePage> safe (this);
    proc.runKitJob ([slot, layers] (KitManager& km)
    {
        auto m = km.getSlot (slot);   // keeps its MIDI note and mixer settings
        m.layers = layers;
        m.mics.clear();   // the new samples replace the drum, its old mics too
        m.micName = {};
        m.rrMode = RoundRobinMode::Cycle;
        km.setSlot (slot, m);
    }, [safe, slot, name]
    {
        if (safe != nullptr)
            safe->hint.setText ("Loaded " + name + " onto " + juce::String (getInstrumentName ((Instrument) slot)) + ".", juce::dontSendNotification);
    });
}

void CreatePage::resized()
{
    auto r = getLocalBounds().reduced (10);
    auto left = r.removeFromLeft (300);
    r.removeFromLeft (10);

    auto src = left.removeFromTop (left.getHeight() / 2 - 5);
    left.removeFromTop (10);
    sourcePanel.setBounds (src);
    auto sc = sourcePanel.getContentBounds();
    auto row = sc.removeFromTop (30);
    importBtn.setBounds (row.removeFromLeft (row.getWidth() / 2 - 3));
    row.removeFromLeft (6);
    trackBtn.setBounds (row);
    sc.removeFromTop (8);
    removeBtn.setBounds (sc.removeFromBottom (28).removeFromRight (90));
    sc.removeFromBottom (6);
    list.setBounds (sc);

    cutPanel.setBounds (left);
    auto cc = cutPanel.getContentBounds();
    auto line = [&cc] (juce::Label& l, juce::Component& c)
    {
        auto rw = cc.removeFromTop (28);
        l.setBounds (rw.removeFromLeft (108));
        c.setBounds (rw);
        cc.removeFromTop (8);
    };
    line (drumLabel, drumBox);
    line (sensLabel, sensSlider);
    line (layersLabel, layersBox);
    line (lengthLabel, lengthSlider);
    line (fadeLabel, fadeSlider);

    auto bottom = r.removeFromBottom (112);
    r.removeFromBottom (10);
    viewPanel.setBounds (r);
    view.setBounds (viewPanel.getContentBounds());
    outPanel.setBounds (bottom);
    auto oc = outPanel.getContentBounds();
    summary.setBounds (oc.removeFromTop (22));
    hint.setBounds (oc.removeFromTop (20));
    oc.removeFromTop (8);
    auto br = oc.removeFromTop (30);
    nameLabel.setBounds (br.removeFromLeft (48));
    loadBtn.setBounds (br.removeFromRight (150));
    br.removeFromRight (8);
    saveAllBtn.setBounds (br.removeFromRight (150));
    br.removeFromRight (8);
    saveBtn.setBounds (br.removeFromRight (120));
    br.removeFromRight (12);
    nameEdit.setBounds (br);
}

} // namespace thruma::ui
