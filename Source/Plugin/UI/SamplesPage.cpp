#include "SamplesPage.h"

namespace thruma::ui
{

//==============================================================================
LayerRow::LayerRow (SamplesPage& owner, int layerIndex) : page (owner), layer (layerIndex)
{
    const auto slot = page.getProcessor().getKitManager().getSlot (page.getSelectedInstrument());
    const auto& L = slot.layersOf (page.getSelectedMic())[(size_t) layer];

    title.setText ("Layer " + juce::String (layer + 1), juce::dontSendNotification);
    title.setFont (juce::FontOptions (13.0f, juce::Font::bold));
    addAndMakeVisible (title);

    for (auto* s : { &velLo, &velHi })
    {
        s->setSliderStyle (juce::Slider::IncDecButtons);
        s->setTextBoxStyle (juce::Slider::TextBoxLeft, false, 40, 22);
        s->setRange (1, 127, 1);
        s->setIncDecButtonsMode (juce::Slider::incDecButtonsDraggable_Vertical);
        addAndMakeVisible (s);
    }
    velLo.setValue (juce::jlimit (1, 127, (int) std::lround (L.velLo * 127.0f)), juce::dontSendNotification);
    velHi.setValue (juce::jlimit (1, 127, (int) std::lround (L.velHi * 127.0f)), juce::dontSendNotification);
    velLo.setTooltip ("Lowest velocity for this layer");
    velHi.setTooltip ("Highest velocity for this layer");
    auto apply = [this]
    {
        auto& km = page.getProcessor().getKitManager();
        auto s = km.getSlot (page.getSelectedInstrument());
        auto& ls = s.layersOf (page.getSelectedMic());
        if (layer >= (int) ls.size()) return;
        ls[(size_t) layer].velLo = (float) velLo.getValue() / 127.0f;
        ls[(size_t) layer].velHi = (float) juce::jmax (velLo.getValue(), velHi.getValue()) / 127.0f;
        km.setSlot (page.getSelectedInstrument(), s);
        page.getProcessor().rebuildKit();
    };
    velLo.onValueChange = apply;
    velHi.onValueChange = apply;

    removeBtn.onClick = [this]
    {
        page.getProcessor().getKitManager().removeLayer (page.getSelectedInstrument(), layer, page.getSelectedMic());
        juce::MessageManager::callAsync ([sp = juce::Component::SafePointer<SamplesPage> (&page)] { if (sp != nullptr) sp->kitChanged(); });
    };
    addAndMakeVisible (removeBtn);

    for (int i = 0; i < L.files.size(); ++i)
    {
        const auto f = L.files[i];
        hashes.push_back ((uint64_t) std::hash<std::string>{} (f.getFullPathName().toStdString()));
        auto* b = chips.add (new juce::TextButton (f.getFileNameWithoutExtension()));
        const bool exists = KitManager::sampleExists (f);
        b->setTooltip (f.getFullPathName() + (exists ? "\nClick to preview, Shift-click to remove." : "\nMISSING FILE"));
        if (! exists) b->setColour (juce::TextButton::buttonColourId, colours::danger.withAlpha (0.4f));
        b->onClick = [this, b, f, i]
        {
            const auto mods = juce::ModifierKeys::currentModifiers;
            if (mods.isShiftDown() || mods.isPopupMenu())
            {
                page.getProcessor().getKitManager().removeFile (page.getSelectedInstrument(), layer, i, page.getSelectedMic());
                juce::MessageManager::callAsync ([sp = juce::Component::SafePointer<SamplesPage> (&page)] { if (sp != nullptr) sp->kitChanged(); });
            }
            else page.getProcessor().previewSample (f);
            juce::ignoreUnused (b);
        };
        b->setTriggeredOnMouseDown (false);
        addAndMakeVisible (b);
    }
}

void LayerRow::flash (uint64_t sampleHash, float velocity)
{
    for (size_t i = 0; i < hashes.size() && i < (size_t) chips.size(); ++i)
        if (hashes[i] == sampleHash)
        {
            flashIdx = (int) i;
            flashLevel = 1.0f;
            flashVel = velocity;
            repaint();
            return;
        }
}

bool LayerRow::decay()
{
    if (flashLevel <= 0.0f) return false;
    flashLevel = juce::jmax (0.0f, flashLevel - 0.06f);
    repaint();
    return flashLevel > 0.0f;
}

void LayerRow::paintOverChildren (juce::Graphics& g)
{
    if (flashIdx < 0 || flashIdx >= chips.size()) return;
    const auto b = chips[flashIdx]->getBounds().toFloat().expanded (2.0f);
    // the last-played sample keeps a thin outline; a fresh hit lights it up
    g.setColour (colours::hit.withAlpha (0.45f + 0.55f * flashLevel));
    g.drawRoundedRectangle (b, 5.0f, 2.0f);
    if (flashLevel > 0.0f)
    {
        g.setColour (colours::hit.withAlpha (0.6f * flashLevel));
        g.fillRoundedRectangle (b, 5.0f);
    }
    g.setColour (colours::hit.brighter (0.6f));
    g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
    g.drawText ("PLAYED  vel " + juce::String (juce::roundToInt (flashVel * 127.0f)),
                juce::Rectangle<int> (getWidth() - 136, (int) b.getY(), 120, (int) b.getHeight()), juce::Justification::centredRight);
}

void LayerRow::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    g.setColour (dragOver ? colours::accent.withAlpha (0.15f) : colours::panelRaised);
    g.fillRoundedRectangle (r, 6.0f);
    g.setColour (dragOver ? colours::accent : colours::outline);
    g.drawRoundedRectangle (r, 6.0f, 1.0f);
    g.setColour (colours::textDim);
    g.setFont (juce::FontOptions (11.0f));
    g.drawText ("vel", 96, 8, 24, 22, juce::Justification::centredLeft);
    g.drawText ("-", 214, 8, 12, 22, juce::Justification::centred);
}

void LayerRow::resized()
{
    auto r = getLocalBounds().reduced (8, 6);
    auto top = r.removeFromTop (24);
    title.setBounds (top.removeFromLeft (84));
    top.removeFromLeft (30);
    velLo.setBounds (top.removeFromLeft (92));
    top.removeFromLeft (14);
    velHi.setBounds (top.removeFromLeft (92));
    removeBtn.setBounds (top.removeFromRight (70));
    r.removeFromTop (6);
    layoutChips (r, true);
}

int LayerRow::layoutChips (juce::Rectangle<int> r, bool apply) const
{
    int x = r.getX(), y = r.getY();
    for (auto* c : chips)
    {
        const int w = juce::jlimit (60, 180, juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (13.0f), c->getButtonText()) + 20);
        if (x + w > r.getRight() - 130 && x > r.getX()) { x = r.getX(); y += 28; }   // right: "PLAYED"
        if (apply) c->setBounds (x, y, w, 24);
        x += w + 6;
    }
    return y + 24;
}

int LayerRow::heightForWidth (int width) const
{
    // same geometry as resized(): 6 px margins, 24 px header, 6 px gap, then the chip lines
    const auto area = juce::Rectangle<int> (0, 0, width, 10000).reduced (8, 6).withTrimmedTop (30);
    return layoutChips (area, false) + 10;
}

void LayerRow::filesDropped (const juce::StringArray& files, int, int)
{
    dragOver = false;
    juce::Array<juce::File> fs;
    for (auto& f : files) if (KitManager::isAudioFile (juce::File (f))) fs.add (juce::File (f));
    page.getProcessor().getKitManager().addFilesToLayer (page.getSelectedInstrument(), layer, fs, page.getSelectedMic());
    juce::MessageManager::callAsync ([sp = juce::Component::SafePointer<SamplesPage> (&page)] { if (sp != nullptr) sp->kitChanged(); });
}

//==============================================================================
SamplesPage::SamplesPage (ThrumaProcessor& p) : proc (p)
{
    browser = std::make_unique<juce::FileBrowserComponent> (
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
            | juce::FileBrowserComponent::canSelectMultipleItems | juce::FileBrowserComponent::filenameBoxIsReadOnly,
        juce::File::getSpecialLocation (juce::File::userMusicDirectory), &filter, nullptr);
    browser->addListener (this);
    addAndMakeVisible (browserPanel);
    addAndMakeVisible (*browser);

    addBtn.setTooltip ("Add the selected files to the selected instrument (auto-sorted into velocity layers by loudness).");
    importBtn.setTooltip ("Import a whole folder: files are assigned to instruments by name (kick, snare, tom, hat, crash, ride, china, splash).");
    addBtn.onClick = [this] { addFiles (browserSelection()); };
    importBtn.onClick = [this]
    {
        chooser = std::make_unique<juce::FileChooser> ("Import sample folder", browser->getRoot());
        juce::Component::SafePointer<SamplesPage> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File()) return;
            auto unassigned = std::make_shared<juce::StringArray>();
            auto n = std::make_shared<int> (0);
            const auto folder = fc.getResult();
            safe->proc.runKitJob ([folder, unassigned, n] (KitManager& km) { *n = km.importFolder (folder, unassigned.get()); },
                                  [safe, unassigned, n]
            {
                if (safe == nullptr) return;
                safe->hint.setText ("Imported " + juce::String (*n) + " files" + (unassigned->isEmpty() ? juce::String() : ", " + juce::String (unassigned->size()) + " not recognised by name"),
                                    juce::dontSendNotification);
                safe->refreshNow();
            });
        });
    };
    loadBtn.onClick = [this]
    {
        chooser = std::make_unique<juce::FileChooser> ("Load kit", juce::File::getSpecialLocation (juce::File::userDocumentsDirectory), "*.thrumakit");
        juce::Component::SafePointer<SamplesPage> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File()) return;
            auto ok = std::make_shared<bool> (false);
            const auto file = fc.getResult();
            safe->proc.runKitJob ([file, ok] (KitManager& km) { *ok = km.loadKitFile (file); }, [safe, ok]
            {
                if (safe == nullptr) return;
                if (! *ok) safe->hint.setText ("Not a Thruma kit file.", juce::dontSendNotification);
                safe->refreshNow();
            });
        });
    };
    saveBtn.onClick = [this]
    {
        chooser = std::make_unique<juce::FileChooser> ("Save kit", juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                                                                        .getChildFile (proc.getKitManager().getKitName() + ".thrumakit"), "*.thrumakit");
        juce::Component::SafePointer<SamplesPage> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File()) return;
            auto f = fc.getResult().withFileExtension ("thrumakit");
            safe->proc.getKitManager().setKitName (f.getFileNameWithoutExtension());
            safe->hint.setText (safe->proc.getKitManager().saveKitFile (f) ? "Saved " + f.getFileName() : "Could not save kit.", juce::dontSendNotification);
            safe->kitChanged();
        });
    };
    clearAllBtn.onClick = [this]
    {
        proc.getKitManager().clearAll();
        proc.getKitManager().setKitName ("Untitled Kit");
        kitChanged();
    };
    for (auto* b : { &addBtn, &importBtn, &loadBtn, &saveBtn, &clearAllBtn }) addAndMakeVisible (b);

    addAndMakeVisible (kitPanel);
    kitName.setFont (juce::FontOptions (15.0f, juce::Font::bold));
    addAndMakeVisible (kitName);
    instrumentList.setModel (this);
    instrumentList.setRowHeight (30);
    instrumentList.setColour (juce::ListBox::backgroundColourId, colours::panel);
    addAndMakeVisible (instrumentList);
    instrumentList.selectRow (rowForSlot (selectedInstrument));

    addAndMakeVisible (detailPanel);
    detailTitle.setFont (juce::FontOptions (17.0f, juce::Font::bold));
    addAndMakeVisible (detailTitle);
    midiLabel.setText ("MIDI note", juce::dontSendNotification);
    midiLabel.setColour (juce::Label::textColourId, colours::textDim);
    addAndMakeVisible (midiLabel);
    midiNote.setSliderStyle (juce::Slider::IncDecButtons);
    midiNote.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 44, 24);
    midiNote.setRange (0, 127, 1);
    midiNote.onValueChange = [this]
    {
        // whoever had that note takes this drum's old one (two drums on one note: only the first would play)
        proc.getKitManager().setMidiNoteSwapping (selectedInstrument, (int) midiNote.getValue());
        proc.rebuildKit();
        refreshNow();
    };
    addAndMakeVisible (midiNote);
    learnBtn.setTooltip ("Learn: click, then hit a pad or key - this drum takes the note that comes in");
    learnBtn.onClick = [this]
    {
        if (proc.getMidiLearnSlot() == selectedInstrument) proc.cancelMidiLearn();
        else proc.startMidiLearn (selectedInstrument);
    };
    addAndMakeVisible (learnBtn);
    rrMode.addItem ("Round robin", 1);
    rrMode.addItem ("Random", 2);
    rrMode.setTooltip ("How samples within a velocity layer alternate.");
    rrMode.onChange = [this]
    {
        auto s = proc.getKitManager().getSlot (selectedInstrument);
        s.rrMode = rrMode.getSelectedId() == 2 ? RoundRobinMode::Random : RoundRobinMode::Cycle;
        proc.getKitManager().setSlot (selectedInstrument, s);
        proc.rebuildKit();
    };
    addAndMakeVisible (rrMode);
    autoVelBtn.setTooltip ("Spread velocity ranges evenly across the layers.");
    autoVelBtn.onClick = [this] { proc.getKitManager().autoDistributeVelocities (selectedInstrument, selectedMic); kitChanged(); };
    clearInstBtn.onClick = [this] { proc.getKitManager().clearSlot (selectedInstrument); selectedMic = 0; kitChanged(); };

    // --- mics: the drum's main mic and its extra mics (room, overheads...) ---
    micLabel.setText ("Mic", juce::dontSendNotification);
    micLabel.setColour (juce::Label::textColourId, colours::textDim);
    addAndMakeVisible (micLabel);
    micBox.setTooltip ("Which mic's samples are shown below. Every hit plays all of a drum's mics, with the same velocity layer and round robin.");
    micBox.onChange = [this]
    {
        if (micBox.getSelectedId() > 0 && micBox.getSelectedId() - 1 != selectedMic) { selectedMic = micBox.getSelectedId() - 1; refreshDetail(); }
    };
    addAndMakeVisible (micBox);
    addMicBtn.setTooltip ("Add a mic to this drum (room, overheads, sub...): pick its .tci / .tde, or its WAV files.\n"
                          "Loading a .tci or .tde already brings the drum's other mic files from the same folder.");
    addMicBtn.onClick = [this]
    {
        const int slot = selectedInstrument;
        juce::Component::SafePointer<SamplesPage> safe (this);
        chooser = std::make_unique<juce::FileChooser> ("Add a mic to " + proc.getKitManager().getSlotName (slot),
                                                       KitManager::getTdeLibraryFolder().getParentDirectory(),
                                                       KitManager::drumFilePattern() + ";*.wav;*.wave;*.aif;*.aiff;*.flac");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectMultipleItems,
                              [safe, slot] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResults().isEmpty()) return;
            const auto files = fc.getResults();
            auto err = std::make_shared<juce::String>();
            auto mic = std::make_shared<int> (-1);
            safe->proc.runKitJob ([slot, files, err, mic] (KitManager& km) { *mic = km.loadMicFiles (slot, -1, files, *err); }, [safe, err, mic, slot]
            {
                if (safe == nullptr) return;
                if (*mic > 0 && safe->selectedInstrument == slot) safe->selectedMic = *mic;
                safe->hint.setText (*mic > 0 ? "Added the " + safe->proc.getKitManager().getSlot (slot).getMicName (*mic) + " mic" : *err, juce::dontSendNotification);
                safe->proc.syncMixer();
                safe->refreshNow();
            });
        });
    };
    renameMicBtn.setTooltip ("Rename the selected mic");
    renameMicBtn.onClick = [this]
    {
        const int slot = selectedInstrument, mic = selectedMic;
        renameWindow = std::make_unique<juce::AlertWindow> ("Rename mic", "Name of this mic of " + proc.getKitManager().getSlotName (slot), juce::MessageBoxIconType::NoIcon);
        renameWindow->addTextEditor ("name", proc.getKitManager().getSlot (slot).getMicName (mic));
        renameWindow->addButton ("OK", 1, juce::KeyPress (juce::KeyPress::returnKey));
        renameWindow->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
        juce::Component::SafePointer<SamplesPage> safe (this);
        renameWindow->enterModalState (true, juce::ModalCallbackFunction::create ([safe, slot, mic] (int result)
        {
            if (safe == nullptr || safe->renameWindow == nullptr) return;
            if (result == 1) safe->proc.getKitManager().renameMic (slot, mic, safe->renameWindow->getTextEditorContents ("name"));
            safe->renameWindow.reset();
            safe->refreshNow();
        }), false);
    };
    removeMicBtn.setTooltip ("Remove the selected mic from this drum");
    removeMicBtn.onClick = [this]
    {
        if (selectedMic < 1) return;
        proc.getKitManager().removeMic (selectedInstrument, selectedMic);
        selectedMic = 0;
        proc.syncMixer();
        kitChanged();
    };
    for (auto* b : { &addMicBtn, &renameMicBtn, &removeMicBtn }) addAndMakeVisible (b);
    addAndMakeVisible (autoVelBtn);
    addAndMakeVisible (clearInstBtn);
    saveTdeBtn.setTooltip ("Save this drum - all its samples, velocity layers and round robin - as one .tde file.");
    loadTdeBtn.setTooltip ("Load a .tde (or a Slate Trigger .tci) onto this drum - you can also drop one here.\n"
                           "Pick several (In, Room, OH...): the close mic becomes the main mic and every other file one of its mics.");
    saveTdeBtn.onClick = [this]
    {
        const int slot = selectedInstrument;
        juce::Component::SafePointer<SamplesPage> safe (this);
        chooser = std::make_unique<juce::FileChooser> ("Save " + proc.getKitManager().getSlotName (slot) + " as TDE",
                                                       KitManager::getTdeLibraryFolder().getParentDirectory().getChildFile (proc.getKitManager().getSlotName (slot) + ".tde"), "*.tde");
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting, [safe, slot] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File()) return;
            juce::String err;
            const auto f = fc.getResult().withFileExtension ("tde");
            f.getParentDirectory().createDirectory();
            const bool ok = safe->proc.getKitManager().saveSlotTde (slot, f, err);
            safe->hint.setText (ok ? "Saved " + f.getFileName() : err, juce::dontSendNotification);
        });
    };
    loadTdeBtn.onClick = [this]
    {
        const int slot = selectedInstrument;
        juce::Component::SafePointer<SamplesPage> safe (this);
        chooser = std::make_unique<juce::FileChooser> ("Load TDE or TCI for " + proc.getKitManager().getSlotName (slot) + " (pick several: the others become its mics)",
                                                       KitManager::getTdeLibraryFolder().getParentDirectory(), KitManager::drumFilePattern());
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectMultipleItems,
                              [safe, slot] (const juce::FileChooser& fc)
        {
            if (safe != nullptr && ! fc.getResults().isEmpty()) safe->loadTde (slot, fc.getResults());
        });
    };
    addAndMakeVisible (saveTdeBtn);
    addAndMakeVisible (loadTdeBtn);

    saveAllTdeBtn.setTooltip ("Save every drum and pad as its own .tde file, all into one folder.");
    loadTdesBtn.setTooltip ("Load several .tde / .tci files at once - each goes onto the drum it was saved from (a .tci by its name: Kick, Snare...); others go onto new pads.");
    saveAllTdeBtn.onClick = [this]
    {
        auto& km = proc.getKitManager();
        const auto kit = km.getKitName().trim();
        juce::Component::SafePointer<SamplesPage> safe (this);
        chooser = std::make_unique<juce::FileChooser> ("Choose a folder for the TDE files",
                                                       KitManager::getTdeLibraryFolder().getParentDirectory()
                                                           .getChildFile (juce::File::createLegalFileName (kit.isNotEmpty() ? kit : juce::String ("My Kit"))));
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectDirectories, [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File()) return;
            auto folder = fc.getResult();
            if (folder.existsAsFile()) folder = folder.getParentDirectory();
            juce::StringArray errors;
            const int n = safe->proc.getKitManager().saveAllTde (folder, errors);
            safe->hint.setText (n > 0 ? "Saved " + juce::String (n) + " TDE files to " + folder.getFileName()
                                            + (errors.isEmpty() ? juce::String() : " (" + errors[0] + ")")
                                      : errors[0], juce::dontSendNotification);
        });
    };
    loadTdesBtn.onClick = [this]
    {
        juce::Component::SafePointer<SamplesPage> safe (this);
        chooser = std::make_unique<juce::FileChooser> ("Load TDE / TCI files", KitManager::getTdeLibraryFolder().getParentDirectory(), KitManager::drumFilePattern());
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectMultipleItems,
                              [safe] (const juce::FileChooser& fc)
        {
            if (safe != nullptr && ! fc.getResults().isEmpty()) safe->loadTdes (fc.getResults());
        });
    };
    addAndMakeVisible (saveAllTdeBtn);
    addAndMakeVisible (loadTdesBtn);

    layerViewport.setViewedComponent (&layerHolder, false);
    layerViewport.setScrollBarsShown (true, false);
    addAndMakeVisible (layerViewport);

    hint.setColour (juce::Label::textColourId, colours::textDim);
    hint.setFont (juce::FontOptions (12.0f));
    hint.setText ("Drop WAV files on a layer to add round-robin samples, or anywhere here to auto-layer them by loudness.",
                  juce::dontSendNotification);
    addAndMakeVisible (hint);

    for (auto* panel : { &browserPanel, &kitPanel, &detailPanel }) panel->toBack();

    // pads can be renamed (double-click the title)
    detailTitle.onTextChange = [this]
    {
        if (! isPadSlot (selectedInstrument)) return;
        proc.getKitManager().setSlotName (selectedInstrument, detailTitle.getText());
        instrumentList.repaint();
    };
    for (int i = 0; i < kNumKitSlots; ++i) seenHits[(size_t) i] = proc.getHitMonitor().slots[(size_t) i].count.load();
    refreshDetail();
    startTimerHz (30);
}

int SamplesPage::getNumRows()
{
    return kNumInstruments + juce::jmin (kNumPads, proc.getKitManager().getNumUsedPads() + 1);   // + one empty pad
}

void SamplesPage::selectSlot (int slot)
{
    selectedInstrument = juce::jlimit (0, kNumKitSlots - 1, slot);
    selectedMic = 0;
    instrumentList.updateContent();
    instrumentList.selectRow (rowForSlot (selectedInstrument));
    refreshDetail();
}

void SamplesPage::timerCallback()
{
    if (! isVisible()) return;   // the hidden tab skips the work
    // MIDI learn: the button shows it's waiting; a learned note shows up in the note box
    {
        const bool learning = proc.getMidiLearnSlot() == selectedInstrument;
        learnBtn.setButtonText (learning ? "Hit..." : "Learn");
        learnBtn.setToggleState (learning, juce::dontSendNotification);
        if (const auto lc = proc.getLearnCount(); lc != seenLearnCount)
        {
            seenLearnCount = lc;
            const auto [ls, ln] = proc.getLastLearned();
            hint.setText (proc.getKitManager().getSlotName (ls) + " is now on MIDI note " + juce::String (ln), juce::dontSendNotification);
            refreshNow();
        }
    }
    bool listDirty = false;
    const auto& hm = proc.getHitMonitor();
    for (int i = 0; i < kNumKitSlots; ++i)
    {
        const auto c = hm.slots[(size_t) i].count.load (std::memory_order_acquire);
        if (c != seenHits[(size_t) i])
        {
            seenHits[(size_t) i] = c;
            rowFlash[(size_t) i] = 1.0f;
            listDirty = true;
            if (i == selectedInstrument && selectedMic == 0)
                for (auto* r : rows) r->flash (hm.slots[(size_t) i].sampleHash.load(), hm.slots[(size_t) i].velocity.load());
        }
        else if (rowFlash[(size_t) i] > 0.0f)
        {
            rowFlash[(size_t) i] = juce::jmax (0.0f, rowFlash[(size_t) i] - 0.08f);
            listDirty = true;
        }
    }
    for (auto* r : rows) r->decay();
    if (listDirty) instrumentList.repaint();
}

SamplesPage::~SamplesPage()
{
    browser->removeListener (this);
    instrumentList.setModel (nullptr);
}

void SamplesPage::paint (juce::Graphics&) {}

void SamplesPage::resized()
{
    auto r = getLocalBounds().reduced (12);
    auto left = r.removeFromLeft (juce::jmin (330, r.getWidth() / 3));
    r.removeFromLeft (10);
    browserPanel.setBounds (left);
    auto b = browserPanel.getContentBounds();
    auto btns = b.removeFromBottom (28);
    addBtn.setBounds (btns.removeFromLeft (btns.getWidth() / 2 - 3));
    btns.removeFromLeft (6);
    importBtn.setBounds (btns);
    b.removeFromBottom (6);
    browser->setBounds (b);

    auto mid = r.removeFromLeft (210);
    r.removeFromLeft (10);
    kitPanel.setBounds (mid);
    auto k = kitPanel.getContentBounds();
    kitName.setBounds (k.removeFromTop (24));
    auto kb = k.removeFromBottom (28 * 4 + 18);
    {
        auto row = kb.removeFromTop (28); kb.removeFromTop (6);
        saveAllTdeBtn.setBounds (row.removeFromLeft (row.getWidth() / 2 - 3));
        row.removeFromLeft (6);
        loadTdesBtn.setBounds (row);
    }
    loadBtn.setBounds (kb.removeFromTop (28)); kb.removeFromTop (6);
    saveBtn.setBounds (kb.removeFromTop (28)); kb.removeFromTop (6);
    clearAllBtn.setBounds (kb.removeFromTop (28));
    k.removeFromBottom (8);
    instrumentList.setBounds (k);

    detailPanel.setBounds (r);
    auto d = r.reduced (14, 12);
    auto top = d.removeFromTop (30);
    // Buttons first so they always get their width; the title takes what is left.
    clearInstBtn.setBounds (top.removeFromRight (60));
    top.removeFromRight (6);
    autoVelBtn.setBounds (top.removeFromRight (104));
    top.removeFromRight (6);
    loadTdeBtn.setBounds (top.removeFromRight (88));
    top.removeFromRight (6);
    saveTdeBtn.setBounds (top.removeFromRight (88));
    top.removeFromRight (8);
    detailTitle.setBounds (top);
    d.removeFromTop (8);
    auto second = d.removeFromTop (28);
    midiLabel.setBounds (second.removeFromLeft (70));
    midiNote.setBounds (second.removeFromLeft (100));
    second.removeFromLeft (6);
    learnBtn.setBounds (second.removeFromLeft (64));
    second.removeFromLeft (12);
    rrMode.setBounds (second.removeFromLeft (140));
    d.removeFromTop (8);
    auto third = d.removeFromTop (28);
    micLabel.setBounds (third.removeFromLeft (40));
    micBox.setBounds (third.removeFromLeft (juce::jmin (190, juce::jmax (110, third.getWidth() - 290))));
    third.removeFromLeft (10);
    addMicBtn.setBounds (third.removeFromLeft (92));
    third.removeFromLeft (6);
    renameMicBtn.setBounds (third.removeFromLeft (72));
    third.removeFromLeft (6);
    removeMicBtn.setBounds (third.removeFromLeft (96));
    d.removeFromTop (10);
    hint.setBounds (d.removeFromBottom (20));
    d.removeFromBottom (6);
    layerViewport.setBounds (d);

    const int w = layerViewport.getWidth() - layerViewport.getScrollBarThickness() - 2;
    int y = 0;
    for (auto* row : rows)
    {
        const int h = juce::jmax (64, row->heightForWidth (w));   // grows with its sample chips
        row->setBounds (0, y, w, h);
        y += h + 8;
    }
    layerHolder.setSize (w, juce::jmax (y, layerViewport.getHeight()));
}

void SamplesPage::paintListBoxItem (int listRow, juce::Graphics& g, int w, int h, bool selected)
{
    const int row = slotForRow (listRow);   // the kit slot shown on this list row
    const auto slot = proc.getKitManager().getSlot (row);
    int files = 0;
    for (auto& l : slot.layers) files += l.files.size();
    if (selected)
    {
        g.setColour (colours::accent.withAlpha (0.2f));
        g.fillRoundedRectangle (2.0f, 1.0f, (float) w - 4.0f, (float) h - 2.0f, 4.0f);
    }
    if (const float fl = row < kNumKitSlots ? rowFlash[(size_t) row] : 0.0f; fl > 0.0f)
    {
        g.setColour (colours::hit.withAlpha (0.65f * fl));
        g.fillRoundedRectangle (2.0f, 1.0f, (float) w - 4.0f, (float) h - 2.0f, 4.0f);
    }
    if (row == kNumInstruments)
    {
        g.setColour (colours::outline);
        g.drawHorizontalLine (0, 6.0f, (float) w - 6.0f);
    }
    g.setColour (files > 0 ? colours::text : colours::textDim);
    g.setFont (juce::FontOptions (14.0f));
    auto name = proc.getKitManager().getSlotName (row);
    if (isPadSlot (row) && files == 0 && slot.name.isEmpty()) name = "+ " + name;
    g.drawText (name, 10, 0, w - 60, h, juce::Justification::centredLeft);
    g.setColour (colours::textDim);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText (files > 0 ? juce::String (files) : juce::String ("-"), w - 50, 0, 40, h, juce::Justification::centredRight);
}

void SamplesPage::selectedRowsChanged (int last)
{
    if (last < 0) return;
    if (slotForRow (last) != selectedInstrument) selectedMic = 0;
    selectedInstrument = slotForRow (last);
    refreshDetail();
}

void SamplesPage::fileClicked (const juce::File& f, const juce::MouseEvent&)
{
    if (KitManager::isAudioFile (f)) proc.previewSample (f);
}

void SamplesPage::fileDoubleClicked (const juce::File& f)
{
    if (KitManager::isAudioFile (f)) addFiles ({ f });
}

juce::Array<juce::File> SamplesPage::browserSelection() const
{
    juce::Array<juce::File> out;
    for (int i = 0; i < browser->getNumSelectedFiles(); ++i)
        if (KitManager::isAudioFile (browser->getSelectedFile (i))) out.add (browser->getSelectedFile (i));
    return out;
}

void SamplesPage::addFiles (const juce::Array<juce::File>& files)
{
    if (files.isEmpty()) return;
    auto& km = proc.getKitManager();
    juce::Array<juce::File> all;
    for (auto& l : km.getSlot (selectedInstrument).layersOf (selectedMic)) all.addArray (l.files);
    for (auto& f : files) all.addIfNotAlreadyThere (f);
    const int slot = selectedInstrument, mic = selectedMic;
    juce::Component::SafePointer<SamplesPage> safe (this);
    proc.runKitJob ([slot, all, mic] (KitManager& k) { k.setProgressTotal (all.size()); k.assignFiles (slot, all, mic); },
                    [safe] { if (safe != nullptr) safe->refreshNow(); });
}

void SamplesPage::filesDropped (const juce::StringArray& files, int, int)
{
    juce::Array<juce::File> fs, tdes;
    for (auto& f : files) if (KitManager::isDrumFile (juce::File (f))) tdes.add (juce::File (f));
    if (tdes.size() > 1) { loadTdes (tdes); return; }   // several TDEs: each onto its own drum
    for (auto& f : files)
    {
        juce::File file (f);
        if (file.isDirectory())
        {
            juce::Component::SafePointer<SamplesPage> safe (this);
            proc.runKitJob ([file] (KitManager& km) { km.importFolder (file); }, [safe] { if (safe != nullptr) safe->refreshNow(); });
            continue;
        }
        if (KitManager::isDrumFile (file)) { loadTde (selectedInstrument, { file }); return; }
        if (KitManager::isAudioFile (file)) fs.add (file);
    }
    if (! fs.isEmpty()) addFiles (fs);
}

void SamplesPage::loadTde (int slot, const juce::Array<juce::File>& files)
{
    auto err = std::make_shared<juce::String>();
    juce::Component::SafePointer<SamplesPage> safe (this);
    proc.runKitJob ([slot, files, err] (KitManager& km) { km.loadSlotFiles (slot, files, *err); }, [safe, files, err, slot]
    {
        if (safe == nullptr) return;
        const auto m = safe->proc.getKitManager().getSlot (slot);
        safe->hint.setText (err->isNotEmpty() ? *err
                                              : "Loaded " + (files.size() == 1 ? files[0].getFileName() : juce::String (files.size()) + " files")
                                                    + (m.mics.empty() ? juce::String() : " - " + juce::String ((int) m.mics.size() + 1) + " mics"),
                            juce::dontSendNotification);
        safe->proc.syncMixer();
        safe->refreshNow();
    });
}

void SamplesPage::kitChanged()
{
    refreshNow();   // the model changed already; the audio kit follows in the background
    juce::Component::SafePointer<SamplesPage> safe (this);
    proc.runKitJob ({}, [safe] { if (safe != nullptr) safe->refreshNow(); });
}

void SamplesPage::refreshNow()
{
    const auto missing = proc.getMissingSampleFiles();
    if (! missing.isEmpty())
        hint.setText (juce::String (missing.size()) + " sample file(s) missing - they are shown in red.", juce::dontSendNotification);
    instrumentList.updateContent();
    instrumentList.repaint();
    refreshDetail();
}

void SamplesPage::refreshDetail()
{
    kitName.setText (proc.getKitManager().getKitName(), juce::dontSendNotification);
    detailTitle.setText (proc.getKitManager().getSlotName (selectedInstrument), juce::dontSendNotification);
    detailTitle.setEditable (false, isPadSlot (selectedInstrument), false);
    detailTitle.setTooltip (isPadSlot (selectedInstrument) ? "Double-click to rename this pad" : juce::String());
    const auto slot = proc.getKitManager().getSlot (selectedInstrument);
    midiNote.setValue (juce::jmax (0, slot.midiNote), juce::dontSendNotification);
    clearInstBtn.setButtonText (isPadSlot (selectedInstrument) ? "Remove" : "Clear");
    clearInstBtn.setTooltip (isPadSlot (selectedInstrument) ? "Remove this pad" : "Remove this drum's samples");
    rrMode.setSelectedId (slot.rrMode == RoundRobinMode::Random ? 2 : 1, juce::dontSendNotification);

    // mics
    selectedMic = juce::jlimit (0, (int) slot.mics.size(), selectedMic);
    micBox.clear (juce::dontSendNotification);
    for (int m = 0; m <= (int) slot.mics.size(); ++m)
    {
        int files = 0;
        for (auto& l : slot.layersOf (m)) files += l.files.size();
        micBox.addItem (slot.getMicName (m) + (m == 0 && ! slot.mics.empty() ? " (main)" : "") + (files == 0 ? "  - empty" : ""), m + 1);
    }
    micBox.setSelectedId (selectedMic + 1, juce::dontSendNotification);
    renameMicBtn.setEnabled (! slot.isEmpty() || ! slot.mics.empty());
    removeMicBtn.setEnabled (selectedMic > 0);
    addMicBtn.setEnabled ((int) slot.mics.size() < kMaxMics);

    rows.clear();
    const auto& layers = slot.layersOf (selectedMic);
    for (int i = 0; i < (int) layers.size(); ++i)
        layerHolder.addAndMakeVisible (rows.add (new LayerRow (*this, i)));
    if (selectedMic > 0)
        hint.setText ("The " + slot.getMicName (selectedMic) + " mic plays with every " + proc.getKitManager().getSlotName (selectedInstrument)
                          + " hit: same velocity layer and round robin as the " + slot.getMicName (0) + " mic. Drop its WAVs here.",
                      juce::dontSendNotification);
    resized();
}

void SamplesPage::loadTdes (const juce::Array<juce::File>& files)
{
    if (files.size() == 1) { loadTde (selectedInstrument, files); return; }
    auto errors = std::make_shared<juce::StringArray>();
    auto n = std::make_shared<int> (0);
    juce::Component::SafePointer<SamplesPage> safe (this);
    proc.runKitJob ([files, errors, n] (KitManager& km) { *n = km.loadTdeFiles (files, *errors); }, [safe, errors, n]
    {
        if (safe == nullptr) return;
        safe->hint.setText ("Loaded " + juce::String (*n) + " files" + (errors->isEmpty() ? juce::String() : " (" + (*errors)[0] + ")"),
                            juce::dontSendNotification);
        safe->refreshNow();
    });
}

} // namespace thruma::ui
