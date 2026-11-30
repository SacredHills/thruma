// Loads the built Thruma VST3 through JUCE's VST3 hosting layer and exercises it like a DAW would:
// bus layouts, sample rates, odd block sizes, latency/PDC correctness, automation sweeps, MIDI,
// state save/restore across instances and editor creation. Exit code 0 = all checks passed.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include <cmath>
#include <cstring>
#include <iostream>
#include <random>

namespace
{
int failures = 0;

void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  [ok]   " : "  [FAIL] ") << what << std::endl;
    if (! ok) ++failures;
}

juce::AudioProcessorParameter* findParam (juce::AudioPluginInstance& p, const juce::String& name)
{
    for (auto* prm : p.getParameters())
        if (prm->getName (128) == name) return prm;
    return nullptr;
}

void setParamPlain (juce::AudioPluginInstance& p, const juce::String& name, float normalised)
{
    if (auto* prm = findParam (p, name)) prm->setValueNotifyingHost (normalised);
    else check (false, "parameter '" + name + "' exists");
}

/** Decaying noise bursts every 250 ms (snare-like). */
float testSignal (int64_t n, double sr, std::mt19937& rng)
{
    const auto period = (int64_t) (0.25 * sr);
    const double t = (double) (n % period) / sr;
    std::uniform_real_distribution<float> u (-1.0f, 1.0f);
    return (float) (0.6 * std::exp (-t / 0.05)) * u (rng) + 0.0005f * u (rng);
}

struct RunResult { bool finite = true; double energy = 0.0; int midiNotes = 0; };

RunResult run (juce::AudioPluginInstance& p, double sr, int block, double seconds, bool sendMidi)
{
    RunResult r;
    std::mt19937 rng (1);
    const int chans = juce::jmax (p.getTotalNumInputChannels(), p.getTotalNumOutputChannels());
    juce::AudioBuffer<float> buf (chans, block);
    juce::MidiBuffer midi;
    const auto total = (int64_t) (seconds * sr);
    for (int64_t pos = 0; pos < total; pos += block)
    {
        buf.clear();
        for (int i = 0; i < block; ++i)
        {
            const float v = testSignal (pos + i, sr, rng);
            for (int c = 0; c < p.getTotalNumInputChannels(); ++c) buf.setSample (c, i, v);
        }
        midi.clear();
        if (sendMidi && (pos / block) % 20 == 0) midi.addEvent (juce::MidiMessage::noteOn (10, 38, (juce::uint8) 100), 0);
        p.processBlock (buf, midi);
        for (const auto m : midi) if (m.getMessage().isNoteOn()) ++r.midiNotes;
        for (int c = 0; c < p.getTotalNumOutputChannels(); ++c)
            for (int i = 0; i < block; ++i)
            {
                const float v = buf.getSample (c, i);
                if (! std::isfinite (v)) r.finite = false;
                r.energy += (double) v * v;
            }
    }
    return r;
}

/** A host transport that plays from 'pos'. */
struct TestPlayHead : juce::AudioPlayHead
{
    int64_t pos = 0;
    bool playing = true;
    bool reportsPlayFlag = true;   // some hosts move the position but never set the play flag
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setIsPlaying (playing && reportsPlayFlag);
        p.setTimeInSamples (pos);
        p.setTimeInSeconds ((double) pos / 48000.0);
        p.setBpm (120.0);
        return p;
    }
};

/** Number of triggers and whether a learned detection model is stored in the plugin state. */
struct StateInfo { int triggers = -1; bool learned = false; bool overview = false; };

StateInfo inspectState (juce::AudioPluginInstance& p)
{
    StateInfo info;
    juce::MemoryBlock mb;
    p.getStateInformation (mb);
    // The VST3 host wraps the plugin's own state; unwrap the component state and find JUCE's binary-XML block.
    if (auto outer = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
        outer != nullptr && outer->getChildByName ("IComponent") != nullptr)
    {
        juce::MemoryBlock inner;
        inner.fromBase64Encoding (outer->getChildByName ("IComponent")->getAllSubText().trim());
        mb = inner;
    }
    std::unique_ptr<juce::XmlElement> xml;
    for (size_t off = 0; off + 8 < mb.getSize() && xml == nullptr; ++off)
        if (std::memcmp (static_cast<const char*> (mb.getData()) + off, "VC2!", 4) == 0)
            xml = juce::AudioProcessor::getXmlFromBinary (static_cast<const char*> (mb.getData()) + off, (int) (mb.getSize() - off));
    if (xml == nullptr)
    {
        std::cout << "    (could not decode state, " << mb.getSize() << " bytes: " << juce::String::toHexString (mb.getData(), juce::jmin (48, (int) mb.getSize())) << ")" << std::endl;
        return info;
    }
    if (auto* t = xml->getChildByName ("TRIGGERS"))
    {
        juce::MemoryOutputStream mo;
        if (juce::Base64::convertFromBase64 (mo, t->getStringAttribute ("data")) && mo.getDataSize() >= 8)
        {
            uint32_t n;
            std::memcpy (&n, static_cast<const char*> (mo.getData()) + 4, 4);
            info.triggers = (int) n;
            if (std::getenv ("THRUMA_DEBUG_STATE") != nullptr)
            {
                std::cout << "    trigger slots:";
                for (uint32_t i = 0; i < n; ++i)
                {
                    int64_t pos;
                    std::memcpy (&pos, static_cast<const char*> (mo.getData()) + 8 + i * 17, 8);
                    std::cout << " " << (pos - 480000) / 12000.0;
                }
                std::cout << std::endl;
            }
        }
        info.learned = t->hasAttribute ("refDb");
    }
    info.overview = xml->getChildByName ("OVERVIEW") != nullptr;
    return info;
}

/** Play [from, from + seconds) with a running transport, pumping the message thread like a DAW does. */
void playTransport (juce::AudioPluginInstance& p, TestPlayHead& ph, int64_t from, double seconds, int block)
{
    std::mt19937 rng (1);
    const int chans = juce::jmax (p.getTotalNumInputChannels(), p.getTotalNumOutputChannels());
    juce::AudioBuffer<float> buf (chans, block);
    juce::MidiBuffer midi;
    for (int64_t pos = from; pos < from + (int64_t) (seconds * 48000.0); pos += block)
    {
        ph.pos = pos;
        buf.clear();
        for (int i = 0; i < block; ++i)
        {
            const float v = testSignal (pos + i, 48000.0, rng);
            for (int c = 0; c < p.getTotalNumInputChannels(); ++c) buf.setSample (c, i, v);
        }
        midi.clear();
        p.processBlock (buf, midi);
        if ((pos / block) % 8 == 0) juce::MessageManager::getInstance()->runDispatchLoopUntil (1);
    }
    // press stop: a few blocks with the transport halted
    ph.playing = false;
    for (int i = 0; i < 8; ++i) { buf.clear(); midi.clear(); p.processBlock (buf, midi); }
    ph.playing = true;
    juce::MessageManager::getInstance()->runDispatchLoopUntil (150);
}

/** Impulse in -> measure where it comes out; must equal the reported latency (layer mode, empty kit). */
int measureDelay (juce::AudioPluginInstance& p, double sr, int block)
{
    const int chans = juce::jmax (p.getTotalNumInputChannels(), p.getTotalNumOutputChannels());
    juce::AudioBuffer<float> buf (chans, block);
    juce::MidiBuffer midi;
    const int impulseAt = 3000;
    int found = -1;
    float best = 0.0f;
    for (int64_t pos = 0; pos < (int64_t) (sr * 0.5); pos += block)
    {
        buf.clear();
        if (impulseAt >= pos && impulseAt < pos + block)
            for (int c = 0; c < p.getTotalNumInputChannels(); ++c) buf.setSample (c, (int) (impulseAt - pos), 0.5f);
        p.processBlock (buf, midi);
        for (int i = 0; i < block; ++i)
            if (std::abs (buf.getSample (0, i)) > best) { best = std::abs (buf.getSample (0, i)); found = (int) (pos + i); }
    }
    return found - impulseAt;
}
} // namespace

int main (int argc, char** argv)
{
    if (argc < 2)
    {
        std::cout << "usage: ThrumaHostValidator <path/to/Thruma.vst3> [--no-editor]" << std::endl;
        return 2;
    }
    juce::ScopedJuceInitialiser_GUI gui;
    const bool testEditor = ! (argc > 2 && juce::String (argv[2]) == "--no-editor");

    juce::VST3PluginFormat vst3;
    juce::OwnedArray<juce::PluginDescription> types;
    vst3.findAllTypesForFile (types, juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]).getFullPathName());
    check (types.size() == 1, "VST3 bundle contains exactly one plugin");
    if (types.isEmpty()) return 1;
    const auto desc = *types[0];
    std::cout << "Loaded: " << desc.name << " " << desc.version << " by " << desc.manufacturerName << std::endl;

    juce::String err;
    auto plugin = vst3.createInstanceFromDescription (desc, 48000.0, 512, err);
    check (plugin != nullptr, "instantiate (" + err + ")");
    if (plugin == nullptr) return 1;
    check (plugin->getName() == "Thruma", "name");
    check (plugin->acceptsMidi() && plugin->producesMidi(), "MIDI in/out");
    check (plugin->getParameters().size() >= 30, "parameters exposed: " + juce::String (plugin->getParameters().size()));

    // --- stereo, several rates and odd block sizes ---
    for (auto [sr, bs] : { std::pair<double, int> { 44100.0, 64 }, { 48000.0, 512 }, { 96000.0, 1024 }, { 48000.0, 37 }, { 192000.0, 256 } })
    {
        plugin->releaseResources();
        plugin->setRateAndBufferSizeDetails (sr, bs);
        plugin->prepareToPlay (sr, bs);
        const auto r = run (*plugin, sr, bs, 2.0, true);
        check (r.finite && r.energy > 0.0, "process " + juce::String (sr) + " Hz / " + juce::String (bs) + " samples: finite, audible");
        check (plugin->getLatencySamples() > 0, "  reports latency (" + juce::String (plugin->getLatencySamples()) + " samples)");
    }

    // --- latency compensation correctness: layer mode, empty kit -> exact dry delay ---
    setParamPlain (*plugin, "Mode", 1.0f);   // Layer
    for (bool debleed : { false, true })
    {
        setParamPlain (*plugin, "Debleed On", debleed ? 1.0f : 0.0f);
        setParamPlain (*plugin, "Debleed Amount", 0.0f);
        // latency-affecting parameters are applied on the message thread
        for (int i = 0; i < 10; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        plugin->releaseResources();
        plugin->prepareToPlay (48000.0, 256);
        const int delay = measureDelay (*plugin, 48000.0, 256);
        check (delay == plugin->getLatencySamples(), juce::String ("measured delay == reported latency") + (debleed ? " (debleed on)" : "")
                                                         + ": " + juce::String (delay) + " vs " + juce::String (plugin->getLatencySamples()));
    }
    setParamPlain (*plugin, "Debleed Amount", 0.6f);

    // --- mono layout ---
    {
        auto layout = plugin->getBusesLayout();
        layout.inputBuses.getReference (0) = juce::AudioChannelSet::mono();
        layout.outputBuses.getReference (0) = juce::AudioChannelSet::mono();
        plugin->releaseResources();
        check (plugin->setBusesLayout (layout), "mono in/out layout accepted");
        plugin->prepareToPlay (48000.0, 128);
        const auto r = run (*plugin, 48000.0, 128, 1.5, false);
        check (r.finite && r.energy > 0.0, "mono processing");
    }

    // --- sidechain reference + debleed ---
    {
        auto layout = plugin->getBusesLayout();
        layout.inputBuses.getReference (0) = juce::AudioChannelSet::stereo();
        layout.outputBuses.getReference (0) = juce::AudioChannelSet::stereo();
        if (layout.inputBuses.size() > 1) layout.inputBuses.getReference (1) = juce::AudioChannelSet::stereo();
        plugin->releaseResources();
        check (layout.inputBuses.size() > 1 && plugin->setBusesLayout (layout), "stereo + stereo sidechain layout accepted");
        setParamPlain (*plugin, "Debleed On", 1.0f);
        setParamPlain (*plugin, "Reference", 1.0f / 4.0f);   // Sidechain L
        for (int i = 0; i < 10; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        plugin->prepareToPlay (48000.0, 512);
        const auto r = run (*plugin, 48000.0, 512, 2.0, false);
        check (r.finite && r.energy > 0.0, "debleed with sidechain reference");
    }

    // --- automation sweep: random values on every parameter between blocks ---
    {
        plugin->prepareToPlay (48000.0, 256);
        std::mt19937 rng (7);
        std::uniform_real_distribution<float> u (0.0f, 1.0f);
        bool finite = true;
        for (int round = 0; round < 40; ++round)
        {
            for (auto* prm : plugin->getParameters())
                if (prm->isAutomatable()) prm->setValueNotifyingHost (u (rng));
            finite &= run (*plugin, 48000.0, 256, 0.05, true).finite;
        }
        check (finite, "random automation of all parameters stays finite");
    }

    // --- state round trip into a fresh instance ---
    {
        setParamPlain (*plugin, "Sensitivity", 0.33f);
        setParamPlain (*plugin, "Blend", 0.42f);
        setParamPlain (*plugin, "Instrument", 3.0f / 10.0f);
        run (*plugin, 48000.0, 256, 0.02, false);   // deliver queued parameter changes to the processor
        juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
        juce::MemoryBlock state;
        plugin->getStateInformation (state);
        check (state.getSize() > 100, "state saved (" + juce::String ((int) state.getSize()) + " bytes)");
        auto second = vst3.createInstanceFromDescription (desc, 48000.0, 512, err);
        second->setStateInformation (state.getData(), (int) state.getSize());
        second->prepareToPlay (48000.0, 256);
        run (*second, 48000.0, 256, 0.02, false);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
        bool same = true;
        for (int i = 0; i < plugin->getParameters().size(); ++i)
        {
            // compare what the plugin displays: the source instance's host cache holds unquantised values
            const auto a = plugin->getParameters()[i]->getCurrentValueAsText();
            const auto b = second->getParameters()[i]->getCurrentValueAsText();
            if (a != b) { same = false; std::cout << "    differs: " << plugin->getParameters()[i]->getName (64) << " '" << a << "' vs '" << b << "'" << std::endl; }
        }
        check (same, "all parameter values restored in a new instance");
    }

    // --- real-time workflow: just press play - hits appear in the editor, no capture/analyze needed ---
    {
        auto fresh = vst3.createInstanceFromDescription (desc, 48000.0, 512, err);
        TestPlayHead ph;
        fresh->setPlayHead (&ph);
        fresh->prepareToPlay (48000.0, 512);
        struct DirtyWatch : juce::AudioProcessorListener
        {
            int changes = 0;
            void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}
            void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& d) override { if (d.nonParameterStateChanged) ++changes; }
        } dirty;
        fresh->addListener (&dirty);
        playTransport (*fresh, ph, 480000, 12.0, 512);   // 12 s starting at 0:10, a hit every 250 ms
        for (int i = 0; i < 40 && ! inspectState (*fresh).learned; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
        auto st = inspectState (*fresh);
        check (st.triggers >= 47 && st.triggers <= 49, "hits logged live into the editor while playing: " + juce::String (st.triggers) + " (expected 48)");
        check (st.overview, "track audio recorded for the waveform without pressing anything");
        check (st.learned, "detection auto-learned from the track while playing");

        juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
        check (dirty.changes > 0, "new notes tell the host the project changed (so it saves them): " + juce::String (dirty.changes) + " notifications");
        fresh->removeListener (&dirty);
        playTransport (*fresh, ph, 480000, 12.0, 512);   // loop the same section
        juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
        st = inspectState (*fresh);
        check (st.triggers >= 47 && st.triggers <= 49, "replaying a section re-detects without duplicates: " + juce::String (st.triggers));

        // Finalize: playing a different section must not change the notes any more
        const int before = st.triggers;
        setParamPlain (*fresh, "Trigger Source", 0.5f);   // "Edited triggers" = Finalize
        juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
        playTransport (*fresh, ph, 1200000, 6.0, 512);    // a new section that would add ~24 hits when live
        juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
        st = inspectState (*fresh);
        check (st.triggers == before, "finalized notes stay unchanged while playing: " + juce::String (st.triggers) + " (was " + juce::String (before) + ")");
        fresh->releaseResources();
        fresh->setPlayHead (nullptr);
    }

    // --- hosts that do not report the transport properly ---
    for (int variant = 0; variant < 2; ++variant)
    {
        auto inst = vst3.createInstanceFromDescription (desc, 48000.0, 512, err);
        TestPlayHead ph;
        ph.reportsPlayFlag = false;
        if (variant == 0) inst->setPlayHead (&ph);      // position moves, play flag never set
        else inst->setPlayHead (nullptr);               // no position information at all
        inst->prepareToPlay (48000.0, 512);
        playTransport (*inst, ph, 480000, 6.0, 512);
        // hits reach the lane through a background step: let it catch up (slow CI machines need a moment)
        auto st = inspectState (*inst);
        for (int i = 0, last = -1; i < 40 && (st.triggers < 22 || st.triggers != last); ++i)
        {
            last = st.triggers;
            juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
            st = inspectState (*inst);
        }
        check (st.triggers >= 22 && st.triggers <= 25,
               juce::String (variant == 0 ? "host without play flag" : "host without position") + ": notes still appear in the lane: "
                   + juce::String (st.triggers) + " (expected 24)");
        check (st.overview, juce::String (variant == 0 ? "host without play flag" : "host without position") + ": level history recorded");
        inst->releaseResources();
        inst->setPlayHead (nullptr);
    }

    // --- the DAW turns the extra outputs on (one at a time, then all), editor open, audio running in between ---
    {
        auto inst = vst3.createInstanceFromDescription (desc, 48000.0, 512, err);
        TestPlayHead ph;
        inst->setPlayHead (&ph);
        // as an instrument: no main input (Studio One), side-chain off
        auto layout = inst->getBusesLayout();
        layout.inputBuses.getReference (0) = juce::AudioChannelSet::disabled();
        check (inst->setBusesLayout (layout), "instrument layout (no main input) accepted");
        inst->prepareToPlay (48000.0, 512);
        std::unique_ptr<juce::AudioProcessorEditor> ed (testEditor && inst->hasEditor() ? inst->createEditorAndMakeActive() : nullptr);
        if (ed != nullptr) juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
        double worst = 0.0;
        int stepWorst = 0;
        bool allOk = true, audible = true;
        const int numOut = inst->getBusCount (false);
        for (int k = 1; k < numOut; ++k)
        {
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            inst->releaseResources();
            auto l = inst->getBusesLayout();
            for (int j = 1; j <= k; ++j) l.outputBuses.getReference (j) = juce::AudioChannelSet::stereo();
            allOk = allOk && inst->setBusesLayout (l);
            inst->prepareToPlay (48000.0, 512);
            juce::AudioBuffer<float> buf (juce::jmax (inst->getTotalNumInputChannels(), inst->getTotalNumOutputChannels()), 512);
            juce::MidiBuffer midi;
            bool finite = true;
            for (int b = 0; b < 20; ++b)
            {
                buf.clear(); midi.clear();
                if (b % 5 == 0) midi.addEvent (juce::MidiMessage::noteOn (10, 38, (juce::uint8) 110), 0);
                inst->processBlock (buf, midi);
                for (int c = 0; c < buf.getNumChannels(); ++c)
                    for (int i = 0; i < 512; ++i) finite = finite && std::isfinite (buf.getSample (c, i));
            }
            audible = audible && finite;   // (no samples loaded here: what matters is that it keeps running cleanly)
            if (ed != nullptr) juce::MessageManager::getInstance()->runDispatchLoopUntil (60);   // the editor sees the new outputs
            const double dt = juce::Time::getMillisecondCounterHiRes() - t0 - (ed != nullptr ? 60.0 : 0.0);
            if (dt > worst) { worst = dt; stepWorst = k; }
        }
        check (allOk && audible && inst->getTotalNumOutputChannels() == 2 * numOut,
               "DAW turns on all " + juce::String (numOut - 1) + " extra outputs one by one (" + juce::String (inst->getTotalNumOutputChannels()) + " channels), keeps processing cleanly");
        check (worst < 2000.0, "  each output switch takes " + juce::String (worst, 0) + " ms at most (Out " + juce::String (stepWorst + 1) + ")");
        ed.reset();
        inst->releaseResources();
        inst->setPlayHead (nullptr);
    }

    // --- editor ---
    if (testEditor && plugin->hasEditor())
    {
        std::unique_ptr<juce::AudioProcessorEditor> ed (plugin->createEditorAndMakeActive());
        check (ed != nullptr && ed->getWidth() >= 900 && ed->getHeight() >= 600, "editor opens at a sensible size");
        juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
        ed.reset();
    }

    plugin->releaseResources();
    plugin.reset();
    std::cout << (failures == 0 ? "ALL HOST CHECKS PASSED" : "HOST CHECKS FAILED: " + juce::String (failures).toStdString()) << std::endl;
    return failures == 0 ? 0 : 1;
}
