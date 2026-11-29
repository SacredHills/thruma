#include "MixerPage.h"

namespace thruma::ui
{

static constexpr int kStripW = 78, kGap = 6;

MixerStrip::MixerStrip (ThrumaProcessor& p, int s, int m) : proc (p), slot (s), mic (m)
{
    name.setJustificationType (juce::Justification::centred);
    name.setFont (juce::FontOptions (12.0f, juce::Font::bold));
    name.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (name);

    pan.setRange (-100.0, 100.0, 1.0);
    pan.setDoubleClickReturnValue (true, 0.0);
    pan.setRotaryParameters (juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    pan.textFromValueFunction = [] (double v) { return v == 0.0 ? juce::String ("C") : (v < 0 ? "L" : "R") + juce::String (std::abs ((int) v)); };
    pan.setPopupDisplayEnabled (true, true, nullptr);
    pan.onValueChange = [this] { push(); panValue.setText (pan.getTextFromValue (pan.getValue()), juce::dontSendNotification); };
    addAndMakeVisible (pan);

    // the values under the knob and the fader: click and type ("L30", "R 15", "-20", "C" / "-6", "+2.5")
    for (auto* l : { &panValue, &dbValue })
    {
        l->setEditable (true, true, false);
        l->setJustificationType (juce::Justification::centred);
        l->setFont (juce::FontOptions (11.0f));
        l->setColour (juce::Label::textColourId, colours::textDim);
        l->setColour (juce::Label::backgroundWhenEditingColourId, colours::background);
        l->setColour (juce::Label::textWhenEditingColourId, colours::text);
        l->setColour (juce::Label::outlineWhenEditingColourId, colours::accent);
        addAndMakeVisible (l);
    }
    panValue.setTooltip ("Click to type: L30, R15, -20, C");
    dbValue.setTooltip ("Click to type the volume in dB (-inf: type -60 or less)");
    panValue.onTextChange = [this]
    {
        auto t = panValue.getText().trim().toUpperCase();
        double v = 0.0;
        if (t.startsWithChar ('L')) v = -std::abs (t.substring (1).trim().getDoubleValue());
        else if (t.startsWithChar ('R')) v = std::abs (t.substring (1).trim().getDoubleValue());
        else if (t != "C" && t.isNotEmpty()) v = t.getDoubleValue();
        pan.setValue (juce::jlimit (-100.0, 100.0, v));
        panValue.setText (pan.getTextFromValue (pan.getValue()), juce::dontSendNotification);
    };
    dbValue.onTextChange = [this]
    {
        auto t = dbValue.getText().trim().toLowerCase().replace ("db", "").trim();
        fader.setValue (t.contains ("inf") ? -60.0 : juce::jlimit (-60.0, 12.0, t.getDoubleValue()));
        dbValue.setText (fader.getTextFromValue (fader.getValue()), juce::dontSendNotification);
    };

    output.setTooltip (mic > 0 ? "Where this mic plays: Drum = wherever its drum plays; or the main output, or one of Thruma's extra outputs (e.g. all the room mics on one output)."
                               : "Where this drum plays: the main output, or one of Thruma's extra outputs (turn those on in your DAW to give each drum its own channel).");
    output.onChange = [this]
    {
        if (mic > 0) proc.getKitManager().setMicOutput (slot, mic, output.getSelectedId() - 2);   // id 1 = with the drum (-1)
        else proc.getKitManager().setOutput (slot, juce::jmax (0, output.getSelectedId() - 1));
        proc.syncMixer();
    };
    addAndMakeVisible (output);

    fader.setRange (-60.0, 12.0, 0.1);
    fader.setSkewFactorFromMidPoint (-12.0);
    fader.setDoubleClickReturnValue (true, 0.0);
    fader.textFromValueFunction = [] (double v) { return v <= -59.9 ? juce::String ("-inf") : juce::String (v, 1) + " dB"; };
    fader.setPopupDisplayEnabled (true, true, nullptr);
    fader.onValueChange = [this] { push(); dbValue.setText (fader.getTextFromValue (fader.getValue()), juce::dontSendNotification); repaint(); };
    addAndMakeVisible (fader);

    for (auto* b : { &mute, &solo })
    {
        b->setClickingTogglesState (true);
        b->onClick = [this] { push(); };
        addAndMakeVisible (b);
    }
    mute.setColour (juce::TextButton::buttonOnColourId, colours::danger);
    solo.setColour (juce::TextButton::buttonOnColourId, colours::trigger);
    mute.setTooltip (mic > 0 ? "Mute this mic" : "Mute (the drum and all its mics)");
    solo.setTooltip ("Solo");
    solo.setVisible (mic == 0);   // solo works per drum

    groupBox.setTooltip ("Mixer group: strips in a group move together (volume and pan by the same amount, mute and solo alike).\n"
                         "Hold Alt (Option) while moving a control to move only this strip.");
    groupBox.onChange = [this]
    {
        const int sel = groupBox.getSelectedId();
        auto& km = proc.getKitManager();
        if (sel == 999)   // new group with this strip in it
        {
            const int id = km.addGroup ({});
            if (id > 0) km.setStripGroup (slot, mic, id);
        }
        else km.setStripGroup (slot, mic, sel >= 2 && sel - 2 < (int) groupIds.size() ? groupIds[(size_t) sel - 2] : 0);
        proc.markStateChanged();
        if (onGroupsChanged) onGroupsChanged();
    };
    addAndMakeVisible (groupBox);
    refresh();
}

void MixerStrip::refresh()
{
    auto& km = proc.getKitManager();
    const auto m = km.getSlot (slot);
    if (mic > 0 && mic <= (int) m.mics.size())
    {
        const auto& mm = m.mics[(size_t) mic - 1];
        name.setText (km.getSlotName (slot) + "\n" + mm.name, juce::dontSendNotification);
        name.setTooltip (km.getSlotName (slot) + " - " + mm.name + " mic");
        pan.setValue (mm.pan * 100.0f, juce::dontSendNotification);
        fader.setValue (mm.volumeDb <= -59.9f ? -60.0 : mm.volumeDb, juce::dontSendNotification);
        mute.setToggleState (mm.mute, juce::dontSendNotification);
        hasSamples = ! mm.isEmpty();
    }
    else
    {
        const bool hasMics = ! m.mics.empty();
        name.setText (km.getSlotName (slot) + (hasMics ? "\n" + m.getMicName (0) : juce::String()), juce::dontSendNotification);
        name.setTooltip (km.getSlotName (slot) + (hasMics ? " - volume, mute and solo act on all its mics; pan and output on the "
                                                                + m.getMicName (0) + " mic" : juce::String()));
        pan.setValue (m.pan * 100.0f, juce::dontSendNotification);
        fader.setValue (m.volumeDb <= -59.9f ? -60.0 : m.volumeDb, juce::dontSendNotification);
        mute.setToggleState (m.mute, juce::dontSendNotification);
        solo.setToggleState (m.solo, juce::dontSendNotification);
        hasSamples = ! m.isEmpty();
    }
    panValue.setText (pan.getTextFromValue (pan.getValue()), juce::dontSendNotification);
    dbValue.setText (fader.getTextFromValue (fader.getValue()), juce::dontSendNotification);
    refreshOutputs();
    refreshGroups();
    name.setColour (juce::Label::textColourId, hasSamples ? colours::text : colours::textDim);
    repaint();
}

void MixerStrip::refreshMix()
{
    const auto m = proc.getKitManager().getSlot (slot);
    const bool isMic = mic > 0 && mic <= (int) m.mics.size();
    const float vol = isMic ? m.mics[(size_t) mic - 1].volumeDb : m.volumeDb, pn = isMic ? m.mics[(size_t) mic - 1].pan : m.pan;
    pan.setValue (pn * 100.0f, juce::dontSendNotification);
    fader.setValue (vol <= -59.9f ? -60.0 : vol, juce::dontSendNotification);
    mute.setToggleState (isMic ? m.mics[(size_t) mic - 1].mute : m.mute, juce::dontSendNotification);
    if (! isMic) solo.setToggleState (m.solo, juce::dontSendNotification);
    panValue.setText (pan.getTextFromValue (pan.getValue()), juce::dontSendNotification);
    dbValue.setText (fader.getTextFromValue (fader.getValue()), juce::dontSendNotification);
    repaint();
}

void MixerStrip::refreshGroups()
{
    auto& km = proc.getKitManager();
    const auto gs = km.getGroups();
    const int mine = km.getStripGroup (slot, mic);
    groupBox.clear (juce::dontSendNotification);
    groupIds.clear();
    groupBox.addItem ("None", 1);
    groupColour = {};
    for (auto& g : gs)
    {
        groupIds.push_back (g.id);
        groupBox.addItem (g.name + (g.on ? "" : " (off)"), (int) groupIds.size() + 1);
        if (g.id == mine) { groupBox.setSelectedId ((int) groupIds.size() + 1, juce::dontSendNotification); groupColour = juce::Colour (g.colour).withMultipliedAlpha (g.on ? 1.0f : 0.35f); }
    }
    if ((int) gs.size() < KitManager::kMaxGroups) { groupBox.addSeparator(); groupBox.addItem ("New group", 999); }
    if (mine == 0) groupBox.setSelectedId (1, juce::dontSendNotification);
    repaint();
}

void MixerStrip::refreshOutputs()
{
    // "Main", then the extra outputs; ones the host has not turned on are marked
    // mic strips: id 1 = with the drum (-1), id k + 2 = output k; drum strips: id k + 1 = output k
    const int base = mic > 0 ? 2 : 1;
    output.clear (juce::dontSendNotification);
    if (mic > 0) output.addItem ("Drum", 1);   // plays wherever its drum plays
    output.addItem ("Main", base);
    for (int k = 1; k < proc.getBusCount (false) && k <= AuxTargets::kMax; ++k)
    {
        const auto* bus = proc.getBus (false, k);
        output.addItem ("Out " + juce::String (k + 1) + (bus != nullptr && bus->isEnabled() ? "" : "  (off in DAW)"), k + base);
    }
    const auto m = proc.getKitManager().getSlot (slot);
    if (mic > 0 && mic <= (int) m.mics.size()) output.setSelectedId (m.mics[(size_t) mic - 1].output + 2, juce::dontSendNotification);
    else output.setSelectedId (m.output + 1, juce::dontSendNotification);
}

void MixerStrip::push()
{
    const float db = fader.getValue() <= -59.9 ? -100.0f : (float) fader.getValue();
    // grouped: the group's other strips follow, unless Alt is held
    const bool linked = ! juce::ModifierKeys::currentModifiers.isAltDown();
    if (proc.getKitManager().setStripMix (slot, mic, db, (float) pan.getValue() / 100.0f, mute.getToggleState(), solo.getToggleState(), linked)
        && onGroupMoved)
        onGroupMoved();
    proc.syncMixer();
}

void MixerStrip::tick (float peak, float hit)
{
    const float before = meter, beforeHit = hitGlow;
    meter = juce::jmax (peak, meter * 0.86f);
    if (meter < 0.0005f) meter = 0.0f;
    hitGlow = juce::jmax (hit, hitGlow - 0.08f);
    if (meter != before || hitGlow != beforeHit) repaint();
}

void MixerStrip::resized()
{
    auto r = getLocalBounds().reduced (5, 6);
    name.setBounds (r.removeFromTop (30));
    r.removeFromTop (2);
    pan.setBounds (r.removeFromTop (44).withSizeKeepingCentre (44, 44));
    panValue.setBounds (r.removeFromTop (16));
    auto ms = r.removeFromTop (24);
    if (mic > 0) mute.setBounds (ms.withSizeKeepingCentre (ms.getWidth() / 2, ms.getHeight()));
    else
    {
        mute.setBounds (ms.removeFromLeft (ms.getWidth() / 2 - 2));
        ms.removeFromLeft (4);
        solo.setBounds (ms);
    }
    r.removeFromTop (6);
    output.setBounds (r.removeFromTop (22));
    r.removeFromTop (4);
    groupBox.setBounds (r.removeFromTop (22));
    r.removeFromTop (6);
    dbValue.setBounds (r.removeFromBottom (20).expanded (4, 0));
    fader.setBounds (r.removeFromLeft (r.getWidth() - 14));
}

void MixerStrip::paint (juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat().reduced (1.0f);
    // mic strips are a shade darker, so a drum and its mics read as one group
    g.setColour ((mic > 0 ? colours::panel : colours::panelRaised).interpolatedWith (colours::accent, 0.25f * hitGlow));
    g.fillRoundedRectangle (b, 6.0f);
    g.setColour (colours::outline);
    g.drawRoundedRectangle (b, 6.0f, 1.0f);
    if (! groupColour.isTransparent())   // its group's colour along the top
    {
        g.setColour (groupColour);
        g.fillRoundedRectangle (b.withHeight (4.0f).reduced (6.0f, 0.0f).translated (0.0f, 1.0f), 2.0f);
    }


    // meter next to the fader
    const auto fb = fader.getBounds();
    auto mr = juce::Rectangle<float> ((float) fb.getRight() + 2.0f, (float) fb.getY() + 6.0f, 6.0f, (float) fb.getHeight() - 12.0f);
    g.setColour (colours::background);
    g.fillRoundedRectangle (mr, 2.0f);
    if (meter > 0.0f)
    {
        const float db = juce::Decibels::gainToDecibels (meter, -60.0f);
        const float frac = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 66.0f);
        auto lit = mr.removeFromBottom (mr.getHeight() * frac);
        g.setColour (db > -1.0f ? colours::danger : db > -9.0f ? colours::trigger : colours::accent);
        g.fillRoundedRectangle (lit, 2.0f);
    }
}

//==============================================================================
MixerPage::MixerPage (ThrumaProcessor& p) : proc (p)
{
    viewport.setViewedComponent (&holder, false);
    viewport.setScrollBarsShown (false, true);
    addAndMakeVisible (viewport);
    resetBtn.setTooltip ("Every drum, mic and pad back to 0 dB, centre, no mute / solo.");
    resetBtn.onClick = [this]
    {
        for (int i = 0; i < kNumKitSlots; ++i)
        {
            proc.getKitManager().setMix (i, 0.0f, 0.0f, false, false);
            for (int m = 1; m <= (int) proc.getKitManager().getSlot (i).mics.size(); ++m) proc.getKitManager().setMicMix (i, m, 0.0f, 0.0f, false);
        }
        proc.syncMixer();
        for (auto* s : strips) s->refresh();
    };
    addAndMakeVisible (resetBtn);
    groupsLabel.setText ("Groups", juce::dontSendNotification);
    groupsLabel.setColour (juce::Label::textColourId, colours::textDim);
    groupsLabel.setTooltip ("Strips in a group move together. Pick a strip's group in its Group box; click a group here to rename it, "
                            "turn its linking off or delete it. Hold Alt (Option) to move one strip on its own.");
    addAndMakeVisible (groupsLabel);
    addGroupBtn.setTooltip ("Make a new group (then pick it in the strips' Group boxes).");
    addGroupBtn.onClick = [this] { proc.getKitManager().addGroup ({}); proc.markStateChanged(); groupsChanged(); };
    addAndMakeVisible (addGroupBtn);
    for (int i = 0; i < kNumKitSlots; ++i) seen[(size_t) i] = proc.getHitMonitor().slots[(size_t) i].count.load();
    rebuild();
    startTimerHz (30);
}

juce::String MixerPage::currentLayout() const
{
    auto& km = proc.getKitManager();
    juce::String sig (km.getNumUsedPads());
    for (int i = 0; i < kNumKitSlots; ++i)
        if (const auto n = km.getSlot (i).mics.size(); n > 0) sig << " " << i << ":" << (int) n;
    return sig;
}

void MixerPage::rebuildGroupBar()
{
    groupBtns.clear();
    for (auto& g : proc.getKitManager().getGroups())
    {
        auto* b = groupBtns.add (new juce::TextButton (g.name));
        const auto c = juce::Colour (g.colour);
        b->setColour (juce::TextButton::buttonColourId, c.withAlpha (g.on ? 0.55f : 0.15f));
        b->setColour (juce::TextButton::textColourOffId, g.on ? colours::text : colours::textDim);
        b->setTooltip (g.name + (g.on ? " - linked" : " - off (its strips move on their own)") + ". Click for options.");
        const int id = g.id;
        b->onClick = [this, id, on = g.on, name = g.name]
        {
            juce::PopupMenu m;
            m.addItem (1, "Linked", true, on);
            m.addItem (2, "Rename...");
            m.addSeparator();
            m.addItem (3, "Delete group");
            juce::Component::SafePointer<MixerPage> safe (this);
            m.showMenuAsync (juce::PopupMenu::Options(), [safe, id, on, name] (int r)
            {
                if (safe == nullptr || r == 0) return;
                auto& km = safe->proc.getKitManager();
                if (r == 1) km.setGroupOn (id, ! on);
                if (r == 3) km.removeGroup (id);
                if (r == 2)
                {
                    safe->renameWindow = std::make_unique<juce::AlertWindow> ("Rename group", juce::String(), juce::MessageBoxIconType::NoIcon);
                    safe->renameWindow->addTextEditor ("name", name);
                    safe->renameWindow->addButton ("OK", 1, juce::KeyPress (juce::KeyPress::returnKey));
                    safe->renameWindow->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
                    safe->renameWindow->enterModalState (true, juce::ModalCallbackFunction::create ([safe, id] (int res)
                    {
                        if (safe == nullptr || safe->renameWindow == nullptr) return;
                        if (res == 1) safe->proc.getKitManager().renameGroup (id, safe->renameWindow->getTextEditorContents ("name"));
                        safe->renameWindow.reset();
                        safe->proc.markStateChanged();
                        safe->groupsChanged();
                    }), false);
                    return;
                }
                safe->proc.markStateChanged();
                safe->groupsChanged();
            });
        };
        addAndMakeVisible (b);
    }
    addGroupBtn.setEnabled ((int) groupBtns.size() < KitManager::kMaxGroups);
    resized();
}

void MixerPage::groupsChanged()
{
    rebuildGroupBar();
    for (auto* s : strips) s->refreshGroups();
}

void MixerPage::rebuild()
{
    shownLayout = currentLayout();
    const int pads = proc.getKitManager().getNumUsedPads();
    strips.clear();
    for (int row = 0; row < kNumInstruments + pads; ++row)
    {
        const int slot = slotForRow (row);
        holder.addAndMakeVisible (strips.add (new MixerStrip (proc, slot)));
        const int nm = (int) proc.getKitManager().getSlot (slot).mics.size();
        for (int m = 1; m <= nm; ++m) holder.addAndMakeVisible (strips.add (new MixerStrip (proc, slot, m)));
    }
    for (auto* st : strips)
    {
        st->onGroupMoved = [this] { proc.syncMixer(); for (auto* o : strips) o->refreshMix(); };
        st->onGroupsChanged = [this] { groupsChanged(); };
    }
    rebuildGroupBar();
}

void MixerPage::refresh()
{
    for (auto* s : strips) s->refreshOutputs();   // the host may have turned outputs on / off
    if (currentLayout() != shownLayout) { rebuild(); return; }
    for (auto* s : strips) s->refresh();
    rebuildGroupBar();
}

void MixerPage::resized()
{
    auto r = getLocalBounds().reduced (12, 8);
    auto top = r.removeFromTop (30);
    resetBtn.setBounds (top.removeFromRight (120));
    top.removeFromRight (12);
    groupsLabel.setBounds (top.removeFromLeft (54));
    for (auto* b : groupBtns)
    {
        const int w = juce::jlimit (60, 140, juce::GlyphArrangement::getStringWidthInt (juce::FontOptions (14.0f), b->getButtonText()) + 24);
        if (top.getWidth() < w + 90) { b->setBounds ({}); continue; }
        b->setBounds (top.removeFromLeft (w).reduced (0, 2));
        top.removeFromLeft (6);
    }
    addGroupBtn.setBounds (top.removeFromLeft (80).reduced (0, 2));
    r.removeFromTop (6);
    viewport.setBounds (r);
    const int h = juce::jmax (300, r.getHeight() - (strips.size() * (kStripW + kGap) > r.getWidth() ? viewport.getScrollBarThickness() : 0));
    int x = 0;
    for (auto* s : strips)
    {
        if (s->getSlot() == kNumInstruments && s->getMic() == 0) x += 10;   // a little gap before the pads
        if (s->getMic() == 1) x -= kGap - 2;                                  // a drum's mics sit close to it
        s->setBounds (x, 0, kStripW, h);
        x += kStripW + kGap;
    }
    holder.setSize (juce::jmax (x, r.getWidth()), h);
}

void MixerPage::paint (juce::Graphics& g)
{
    g.fillAll (colours::background);
}

void MixerPage::timerCallback()
{
    if (! isVisible()) return;
    if (++layoutCheck % 15 == 0 && currentLayout() != shownLayout) rebuild();
    auto& mx = proc.getMixer();
    const auto& hm = proc.getHitMonitor();
    std::array<bool, kNumKitSlots> hits {};   // a hit lights the drum and all its mic strips
    for (size_t i = 0; i < (size_t) kNumKitSlots; ++i)
        if (const auto c = hm.slots[i].count.load (std::memory_order_acquire); c != seen[i]) { seen[i] = c; hits[i] = true; }
    for (auto* s : strips)
    {
        const auto i = (size_t) s->getSlot();
        const float peak = s->getMic() > 0 && s->getMic() <= kMaxMics ? mx.slots[i].mics[(size_t) s->getMic() - 1].meter.exchange (0.0f, std::memory_order_relaxed)
                                                                       : mx.slots[i].meter.exchange (0.0f, std::memory_order_relaxed);
        s->tick (peak, hits[i] ? 1.0f : 0.0f);
    }
}

} // namespace thruma::ui
