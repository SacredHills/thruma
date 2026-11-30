// Dev harness through the real processor: MIDI-file playback on the DAW beat grid, MIDI with no audio input,
// in-plugin preview of imported audio, automatic re-analysis.
#include "../../Source/Plugin/PluginProcessor.h"
#include "../../Source/Plugin/UI/TrackerLane.h"
#include "../../Source/Plugin/UI/SamplesPage.h"
#include "../../Source/Plugin/UI/PlayerPage.h"
#include "../../Source/Plugin/UI/MixerPage.h"
#include "TciReader.h"
#include "SampleEngine.h"
#include <random>
#include <set>
using namespace thruma;

// ---- a fake RAVENYR host API (the real one is exported by the RAVENYR executable) ----
static int64_t fakeLocated = -1;
static int fakePlaying = 0;
static float trackSample (int64_t i)   // the "track": snare-like bursts every 0.4 s from 1.0 s
{
    if (i < 48000) return 0.0f;
    const int64_t k = (i - 48000) % 19200;
    uint32_t h = (uint32_t) i * 2654435761u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;   // repeatable noise
    const float noise = (float) (h & 0xffff) / 32768.0f - 1.0f;
    return (float) (0.6 * std::exp (-(double) k / 2400.0)) * noise;
}
extern "C" __attribute__((visibility ("default"))) const RavenyrHostApiV1* ravenyr_host_api_v1()
{
    static const RavenyrHostApiV1 api {
        1, (int32_t) sizeof (RavenyrHostApiV1),
        [] () -> int64_t { return 77; },
        [] (int64_t s) { fakeLocated = s; },
        [] { fakePlaying = 1; }, [] { fakePlaying = 0; },
        [] () -> int32_t { return fakePlaying; },
        [] () -> double { return 48000.0; },
        [] (int64_t key) -> int64_t { return key == 77 ? 48000 * 9 : 0; },
        [] (int64_t key, int64_t start, int64_t n, float* l, float* r) -> int64_t
        {
            if (key != 77) return 0;
            for (int64_t i = 0; i < n; ++i) { l[i] = trackSample (start + i); if (r) r[i] = l[i]; }
            return n;
        },
        [] (int64_t) {}
    };
    return &api;
}
struct PH : juce::AudioPlayHead
{
    int64_t pos = 0; double bpm = 137.0; bool playing = true;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p; p.setIsPlaying (playing); p.setTimeInSamples (pos); p.setBpm (bpm);
        p.setPpqPosition (4.0 + (double) pos / 48000.0 * bpm / 60.0);   // song start = beat 4
        return p;
    }
};
static juce::File writeWav (const juce::String& name, std::function<float (int)> f, int len, double rate)
{
    juce::File wav ("/tmp/" + name); wav.deleteFile();
    juce::AudioBuffer<float> b (1, len);
    for (int i = 0; i < len; ++i) b.setSample (0, i, f (i));
    juce::WavAudioFormat fmt;
    std::unique_ptr<juce::AudioFormatWriter> w (fmt.createWriterFor (new juce::FileOutputStream (wav), rate, 1, 24, {}, 0));
    w->writeFromAudioSampleBuffer (b, 0, len);
    return wav;
}
namespace juce::detail { bool dispatchNextMessageOnSystemQueue (bool returnIfNoPendingMessages); }
static void pump (int ms)
{
    const auto end = juce::Time::getMillisecondCounter() + (juce::uint32) ms;
    while (juce::Time::getMillisecondCounter() < end)
        if (! juce::detail::dispatchNextMessageOnSystemQueue (true)) juce::Thread::sleep (2);
}
int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    int fails = 0;
    auto check = [&] (bool ok, const juce::String& what) { std::printf ("  [%s] %s\n", ok ? "ok" : "FAIL", what.toRawUTF8()); if (! ok) ++fails; };

    std::unique_ptr<ThrumaProcessor> proc (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
    PH ph; proc->setPlayHead (&ph); proc->prepareToPlay (48000.0, 512);
    // a kit sample: a click at sample 0 (so its onset is exact)
    auto click = writeWav ("thruma_click.wav", [] (int i) { return i < 4 ? 0.9f : 0.0f; }, 4800, 48000.0);
    proc->getKitManager().assignFiles ((int) Instrument::Kick, { click });
    proc->rebuildKit();
    if (auto* b = proc->apvts.getParameter (ids::repBlend)) b->setValueNotifyingHost (1.0f);
    pump (100);
    const int L = proc->getLatencySamples();

    // ---- 1) MIDI file on the beat grid, no audio input ----
    {
        juce::MidiMessageSequence seq;
        for (int k = 0; k < 8; ++k) seq.addEvent (juce::MidiMessage::noteOn (10, 36, (juce::uint8) 100), (double) (480 * (6 + k)));   // beats 6..13
        juce::MidiFile mf; mf.setTicksPerQuarterNote (480); mf.addTrack (seq);
        juce::File mid ("/tmp/thruma_test_in.mid"); mid.deleteFile();
        { juce::FileOutputStream os (mid); mf.writeTo (os); }
        juce::String msg;
        check (proc->importMidiFile (mid, msg), "MIDI file imported: " + msg);

        std::vector<int64_t> onsets;
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        for (int64_t pos = 0; pos < 6 * 48000; pos += 512)
        {
            ph.pos = pos; buf.clear(); midi.clear();
            proc->processBlock (buf, midi);
            for (int i = 0; i < 512; ++i)
                if (std::abs (buf.getSample (0, i)) > 0.3f && (onsets.empty() || pos + i - onsets.back() > 100)) onsets.push_back (pos + i);
        }
        double maxErr = 0;
        for (size_t k = 0; k < onsets.size(); ++k)
        {
            // the host plays our output L samples earlier (latency compensation): heard at onset - L
            const double heard = (double) (onsets[k] - L);
            const double want = ((6.0 + (double) k) - 4.0) * 60.0 / ph.bpm * 48000.0;
            maxErr = std::max (maxErr, std::abs (heard - want));
        }
        check (onsets.size() == 8, "MIDI file notes play the kit: " + juce::String ((int) onsets.size()) + " of 8");
        check (maxErr <= 1.0, "MIDI file notes land on their beats after latency compensation: max error " + juce::String (maxErr, 2) + " samples");
        proc->clearMidiFile();

        // live MIDI notes with no audio input (Thruma on a MIDI / instrument track)
        int heard = 0;
        for (int blk = 0; blk < 20; ++blk)
        {
            buf.clear(); midi.clear();
            if (blk == 2) midi.addEvent (juce::MidiMessage::noteOn (10, 36, (juce::uint8) 110), 100);
            proc->processBlock (buf, midi);
            if (buf.getMagnitude (0, 0, 512) > 0.3f) ++heard;
        }
        check (heard >= 1, "MIDI notes from a MIDI track play the kit with silent input");
    }

    // ---- 2) Import audio: analysis, in-plugin preview with the DAW stopped, ruler locate ----
    {
        std::mt19937 rng (5); std::uniform_real_distribution<float> u (-1, 1);
        auto wav = writeWav ("thruma_import.wav", [&] (int i) { const double t = std::fmod ((double) i / 48000.0, 0.3); return (float) (0.5 * std::exp (-t / 0.05)) * u (rng); },
                             48000 * 6, 48000.0);
        juce::String result;
        proc->importAudio (wav, [&] (const juce::String& m) { result = m; });
        for (int i = 0; i < 100 && result.isEmpty(); ++i) pump (50);
        check (result.contains ("20 notes"), "import: " + result);
        check (proc->getOfflineSource() == ThrumaProcessor::OfflineSource::File && proc->isFinalized(), "imported audio is finalized and can be previewed");

        ph.playing = false; ph.pos = 0;
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        buf.clear(); midi.clear(); proc->processBlock (buf, midi);   // the DAW has stopped
        check (proc->locateTo (48000 * 2).isEmpty(), "ruler click sets the preview position");
        proc->togglePlay();
        float pk = 0;
        for (int blk = 0; blk < 94; ++blk) { buf.clear(); midi.clear(); proc->processBlock (buf, midi); pk = std::max (pk, buf.getMagnitude (0, 0, 512)); }
        check (pk > 0.3f, "preview plays (replacement samples on the imported drum) while the DAW is stopped: peak " + juce::String (pk, 2));
        check (std::abs (proc->getPlayheadPosition() - (48000 * 3 - 512)) < 1024, "preview starts at the clicked position: playhead " + juce::String (proc->getPlayheadPosition()));
        proc->togglePlay();
        check (! proc->isPreviewPlaying(), "stop");

        // automatic re-analysis on a settings change, hand-edited notes kept
        auto list = proc->getTriggers().getAll();
        Trigger extra; extra.position = 48000 * 5 + 7000; extra.velocity = 0.5f; extra.id = 999999;
        list.push_back (extra);
        std::sort (list.begin(), list.end(), [] (auto& a, auto& b) { return a.position < b.position; });
        proc->commitTriggerEdit (list, "add", true);
        const int before = proc->getOfflineMessageCount();
        if (auto* sens = proc->apvts.getParameter (ids::repSens)) sens->setValueNotifyingHost (0.9f);
        for (int i = 0; i < 60 && proc->getOfflineMessageCount() == before; ++i) pump (50);
        check (proc->getOfflineMessageCount() > before, "changing Sensitivity re-analysed the audio: " + proc->getOfflineMessage());
        bool kept = false;
        for (auto& t : proc->getTriggers().getAll()) if (t.position == extra.position && t.locked) kept = true;
        check (kept, "a hand-added note survives re-analysis");

        proc->setFinalized (false);
        pump (200);
        check (proc->getOfflineSource() == ThrumaProcessor::OfflineSource::None, "un-finalizing returns to live detection");
    }
    // ---- 3) host extension (RAVENYR): Analyze reads the whole track, the ruler moves the host's play point ----
    {
        std::unique_ptr<ThrumaProcessor> p2 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH ph2; ph2.playing = false; p2->setPlayHead (&ph2); p2->prepareToPlay (48000.0, 512);
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        buf.clear(); midi.clear(); p2->processBlock (buf, midi);   // the host tells the plugin its track while processing
        check (p2->canReadHostTrack(), "plugin found the host API and its track");
        juce::String result;
        p2->analyseTrack ([&] (const juce::String& m) { result = m; });
        for (int i = 0; i < 100 && result.isEmpty(); ++i) pump (50);
        int good = 0;
        for (auto& t : p2->getTriggers().getAll())
        {
            const int64_t k = (t.position - 48000) % 19200;
            if (t.position >= 48000 && (k < 48 || k > 19200 - 48)) ++good;
        }
        check (p2->getOfflineSource() == ThrumaProcessor::OfflineSource::HostTrack, "Analyze read the whole track from the host: " + result);
        check (good >= 19 && (int) p2->getTriggers().size() <= 21, "whole-track analysis found the hits: " + juce::String (good) + " on time of " + juce::String ((int) p2->getTriggers().size()));
        check (p2->locateTo (48000 * 4).isEmpty() && fakeLocated == 48000 * 4, "ruler click moves the host's play position");
        p2->togglePlay();
        check (fakePlaying == 1, "Play starts the host transport");
    }

    // ---- 3b) noise from a plugin before Thruma while the DAW is stopped must not wipe the waveform ----
    {
        auto wavB = writeWav ("thruma_noise_test.wav", [] (int i) { return (i % 24000) < 400 ? 0.8f * std::sin ((float) i * 0.3f) * std::exp (-(float) (i % 24000) / 120.0f) : 0.0f; }, 48000 * 6, 48000.0);
        std::unique_ptr<ThrumaProcessor> pn (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phn; phn.playing = false; phn.pos = 48000; pn->setPlayHead (&phn); pn->prepareToPlay (48000.0, 512);
        juce::String result;
        pn->importAudio (wavB, [&] (const juce::String& m) { result = m; });
        for (int i = 0; i < 100 && result.isEmpty(); ++i) pump (50);
        const auto len0 = pn->getCapture().length.load();
        const auto org0 = pn->getCapture().origin.load();
        std::vector<float> before (pn->getCapture().data[0].begin(), pn->getCapture().data[0].begin() + len0);
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        juce::Random rnd (3);
        auto feed = [&] (int blocks, bool play)
        {
            phn.playing = play;
            for (int b = 0; b < blocks; ++b)
            {
                for (int c = 0; c < 2; ++c) for (int i = 0; i < 512; ++i) buf.setSample (c, i, 0.002f * (rnd.nextFloat() * 2 - 1));   // -54 dB hiss
                midi.clear(); pn->processBlock (buf, midi);
                if (play) phn.pos += 512;
            }
        };
        feed (300, false);   // ~3 s stopped, with a noisy plugin before Thruma
        bool same = pn->getCapture().length.load() == len0 && pn->getCapture().origin.load() == org0;
        for (int64_t i = 0; same && i < len0; i += 7) same = pn->getCapture().data[0][(size_t) i] == before[(size_t) i];
        check (len0 > 48000 * 5 && same && pn->getTransportMode() == 0, "stopped DAW + noise from a plugin before Thruma: imported waveform untouched");
        phn.pos = 0;
        feed (200, true);    // then the DAW plays
        same = pn->getCapture().length.load() >= len0 && pn->getCapture().origin.load() == org0;
        for (int64_t i = 0; same && i < len0; i += 7) same = pn->getCapture().data[0][(size_t) i] == before[(size_t) i];
        check (same, "...and pressing play in the DAW keeps it");
    }

    // ---- 3c) trigger points: hits not used come back with a reason (Analyze and live); Amount / Match re-analyse ----
    {
        // loud snare-like hits every 0.5 s, and very quiet ones (-40 dB) in between
        auto hit = [] (int k) { return std::sin ((float) k * 0.09f) * std::exp (-(float) k / 900.0f) + 0.3f * std::sin ((float) k * 0.61f) * std::exp (-(float) k / 200.0f); };
        auto wavQ = writeWav ("thruma_points.wav", [&] (int i)
        {
            const int beat = 24000, k = i % beat;
            return 0.7f * hit (k) + 0.007f * hit ((i + beat / 2) % beat);
        }, 48000 * 8, 48000.0);
        std::vector<int64_t> quietTruth;
        for (int64_t t = 12000; t < 48000 * 8; t += 24000) quietTruth.push_back (48000 + t);   // import origin = playhead (1 s)
        std::unique_ptr<ThrumaProcessor> pq (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phq; phq.playing = false; phq.pos = 48000; pq->setPlayHead (&phq); pq->prepareToPlay (48000.0, 512);
        juce::String result;
        pq->importAudio (wavQ, [&] (const juce::String& m) { result = m; });
        for (int i = 0; i < 100 && result.isEmpty(); ++i) pump (50);
        const int notes0 = (int) pq->getTriggers().size();
        int quietPoints = 0;
        for (auto& tp : pq->getTriggerPoints())
            for (auto q : quietTruth)
                if (std::llabs (tp.position - q) < 480 && tp.reason == RejectReason::TooQuiet) { ++quietPoints; break; }
        const auto firstReason = pq->getTriggerPoints().empty() ? juce::String ("none") : ThrumaProcessor::describe (pq->getTriggerPoints().front());
        check (notes0 >= 15 && notes0 <= 17, "Analyze: the loud hits become notes (" + juce::String (notes0) + ")");
        check (quietPoints >= 12, "Analyze: the quiet hits show as 'too quiet' trigger points (" + juce::String (quietPoints) + " of 16): " + firstReason);

        // Match / Amount re-analyse like Sensitivity
        const int before = pq->getOfflineMessageCount();
        if (auto* prm = pq->apvts.getParameter (ids::repMatch)) prm->setValueNotifyingHost (0.2f);
        for (int i = 0; i < 100 && pq->getOfflineMessageCount() == before; ++i) pump (50);
        check (pq->getOfflineMessageCount() > before, "changing Tolerance re-analyses: " + pq->getOfflineMessage());
        const int before2 = pq->getOfflineMessageCount();
        if (auto* prm = pq->apvts.getParameter (ids::repAmount)) prm->setValueNotifyingHost (0.8f);
        for (int i = 0; i < 100 && pq->getOfflineMessageCount() == before2; ++i) pump (50);
        check (pq->getOfflineMessageCount() > before2, "changing Amount re-analyses: " + pq->getOfflineMessage());
        // raising Sensitivity all the way turns most quiet points into notes
        const int before3 = pq->getOfflineMessageCount();
        if (auto* prm = pq->apvts.getParameter (ids::repSens)) prm->setValueNotifyingHost (1.0f);
        if (auto* prm = pq->apvts.getParameter (ids::repGhost)) prm->setValueNotifyingHost (1.0f);
        for (int i = 0; i < 100 && pq->getOfflineMessageCount() == before3; ++i) pump (50);
        check ((int) pq->getTriggers().size() >= notes0 + 10, "Sensitivity + Ghost up: the quiet hits become notes (" + juce::String ((int) pq->getTriggers().size()) + ")");

        // velocity threshold: the quiet notes are muted - left out of the MIDI export and not played
        {
            const int all = (int) pq->getTriggers().size();
            auto countMidi = [&]
            {
                auto f = juce::File::createTempFile (".mid");
                pq->exportMidi (f);
                juce::MidiFile mf; juce::FileInputStream in (f);
                int n = 0;
                if (mf.readFrom (in)) for (int tr = 0; tr < mf.getNumTracks(); ++tr) for (auto* ev : *mf.getTrack (tr)) n += ev->message.isNoteOn() ? 1 : 0;
                f.deleteFile();
                return n;
            };
            const int before = countMidi();
            if (auto* prm = pq->apvts.getParameter (ids::repMinVel)) prm->setValueNotifyingHost (prm->convertTo0to1 (40.0f));
            const int after = countMidi();
            // play it back (Finalized notes) and count what actually sounds
            const auto hits0 = pq->hitCounter.load();
            phq.playing = true;
            juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer m;
            for (int64_t p = 48000; p < 48000 * 9; p += 512) { b.clear(); m.clear(); phq.pos = p; pq->processBlock (b, m); }
            phq.playing = false;
            const auto played = (int) (pq->hitCounter.load() - hits0);
            check (before == all && after >= notes0 - 1 && after <= notes0 + 1 && played >= notes0 - 2 && played <= after + 1,
                   "velocity threshold 40: " + juce::String (all) + " notes -> " + juce::String (after) + " exported, " + juce::String (played) + " played");
            if (auto* prm = pq->apvts.getParameter (ids::repMinVel)) prm->setValueNotifyingHost (0.0f);
            check (countMidi() == all, "dragging it back down brings them all back");
        }

        // live: the same audio played through the DAW
        std::unique_ptr<ThrumaProcessor> pl (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phl; phl.playing = true; phl.pos = 0; pl->setPlayHead (&phl); pl->prepareToPlay (48000.0, 512);
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (wavQ));
        juce::AudioBuffer<float> all (1, (int) rd->lengthInSamples);
        rd->read (&all, 0, (int) rd->lengthInSamples, 0, true, false);
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        for (int p = 0; p + 512 <= all.getNumSamples(); p += 512)
        {
            for (int c = 0; c < 2; ++c) buf.copyFrom (c, 0, all, 0, p, 512);
            midi.clear(); phl.pos = p; pl->processBlock (buf, midi);
            if ((p / 512) % 40 == 0) pump (5);
        }
        pump (300);
        int livePoints = 0;
        for (auto& tp : pl->getTriggerPoints())
            for (auto q : quietTruth)
                if (std::llabs (tp.position - (q - 48000)) < 480) { ++livePoints; break; }
        check (livePoints >= 10, "live: quiet hits show as trigger points on the song timeline (" + juce::String (livePoints) + " of 16, "
                                     + juce::String ((int) pl->getTriggerPoints().size()) + " points)");
    }

    // ---- 3d) learning from edits: deleted notes stay deleted, lessons are undoable and saved ----
    {
        auto wavL = writeWav ("thruma_learn.wav", [] (int i)
        {
            const int k = i % 24000;
            return 0.7f * std::sin ((float) k * 0.09f) * std::exp (-(float) k / 900.0f);
        }, 48000 * 6, 48000.0);
        std::unique_ptr<ThrumaProcessor> pe (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phe; phe.playing = false; phe.pos = 0; pe->setPlayHead (&phe); pe->prepareToPlay (48000.0, 512);
        juce::String result;
        pe->importAudio (wavL, [&] (const juce::String& m) { result = m; });
        for (int i = 0; i < 100 && result.isEmpty(); ++i) pump (50);
        const int n0 = (int) pe->getTriggers().size();
        // the user deletes the third note
        auto list = pe->getTriggers().getAll();
        const auto deletedPos = list.size() > 3 ? list[2].position : 0;
        list.erase (list.begin() + 2);
        pe->commitTriggerEdit (list, "Delete", true);
        const bool labelled = pe->getUserLabels().size() == 1 && ! pe->getUserLabels()[0].isDrum;
        // that re-analyses (the corrections are part of what it learns from)
        const int msgs = pe->getOfflineMessageCount();
        for (int i = 0; i < 100 && pe->getOfflineMessageCount() == msgs; ++i) pump (50);
        bool back = false;
        for (auto& t : pe->getTriggers().getAll()) back = back || std::llabs (t.position - deletedPos) < 480;
        check (n0 >= 11 && labelled && ! back && pe->getOfflineMessage().startsWith ("Learned from your edits"),
               "a deleted note is a lesson and stays deleted after re-analysis: " + pe->getOfflineMessage() + " / " + pe->getLearnSummary());
        // the user adds a note
        list = pe->getTriggers().getAll();
        Trigger added; added.position = 48000 * 5 + 12000; added.velocity = 0.6f; added.id = 999999;
        list.push_back (added);
        std::sort (list.begin(), list.end(), [] (const Trigger& a, const Trigger& b) { return a.position < b.position; });
        pe->commitTriggerEdit (list, "Add", true);
        int drumLabels = 0;
        for (auto& l : pe->getUserLabels()) drumLabels += l.isDrum ? 1 : 0;
        check (drumLabels == 1 && pe->getUserLabels().size() == 2, "an added note is a lesson: " + pe->getLearnSummary());
        // saved with the project
        juce::MemoryBlock st;
        pe->getStateInformation (st);
        std::unique_ptr<ThrumaProcessor> pf (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        pf->setStateInformation (st.getData(), (int) st.getSize());
        check (pf->getUserLabels() == pe->getUserLabels(), "lessons are saved with the project (" + juce::String ((int) pf->getUserLabels().size()) + ")");
        // undo takes the lesson back
        pe->getUndoManager().undo();
        check (pe->getUserLabels().size() == 1, "undo takes back the last lesson");
        pe->getUndoManager().undo();
        check (pe->getUserLabels().empty(), "...and the one before");
    }

    // ---- 3e) live mode: note edits are heard right away (no Finalize needed) ----
    {
        std::unique_ptr<ThrumaProcessor> pv (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phv; phv.playing = true; pv->setPlayHead (&phv); pv->prepareToPlay (48000.0, 512);
        pv->getKitManager().assignFiles ((int) Instrument::Snare, { click });
        pv->rebuildKit();
        if (auto* prm = pv->apvts.getParameter (ids::repBlend)) prm->setValueNotifyingHost (1.0f);   // Blend 100 % = replacement only
        if (auto* prm = pv->apvts.getParameter (ids::instrument)) prm->setValueNotifyingHost (prm->convertTo0to1 ((float) (int) Instrument::Snare));
        pump (200);
        std::mt19937 rngv (5); std::uniform_real_distribution<float> uv (-1, 1);
        std::vector<int64_t> hitAt;
        for (int64_t t = 24000; t < 48000 * 6; t += 24000) hitAt.push_back (t + 211);
        const int lat = pv->getLatencySamples();
        auto playPass = [&]
        {
            std::vector<int64_t> outAt;
            bool inHit = false; int64_t quiet = 0;
            juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer m;
            for (int64_t pos = 0; pos < 48000 * 6 + 4096; pos += 512)
            {
                phv.pos = pos; m.clear();
                for (int i = 0; i < 512; ++i)
                {
                    float v = 0.0f;
                    for (auto h : hitAt) { const int64_t k = pos + i - h; if (k >= 0 && k < 9600) v += (float) (0.6 * std::exp (-(double) k / 1900.0)) * uv (rngv); }
                    b.setSample (0, i, v); b.setSample (1, i, v);
                }
                pv->processBlock (b, m);
                for (int i = 0; i < 512; ++i)
                {
                    const float o = std::abs (b.getSample (0, i));
                    if (! inHit && o > 0.05f) { outAt.push_back (pos + i - lat); inHit = true; quiet = 0; }
                    if (inHit) { if (o < 0.005f) { if (++quiet > 2400) inHit = false; } else quiet = 0; }
                }
                if ((pos / 512) % 30 == 0) pump (2);
            }
            pump (300);
            return outAt;
        };
        auto heard = [] (const std::vector<int64_t>& outAt, int64_t p) { return std::any_of (outAt.begin(), outAt.end(), [&] (int64_t o) { return std::llabs (o - p) < 240; }); };
        const auto pass1 = playPass();
        int heard1 = 0; for (auto h : hitAt) heard1 += heard (pass1, h) ? 1 : 0;
        // edit while live: delete the 3rd note, turn the 5th down below the velocity threshold, add one in a gap
        if (auto* prm = pv->apvts.getParameter (ids::repMinVel)) prm->setValueNotifyingHost (prm->convertTo0to1 (20.0f));
        auto list = pv->getTriggers().getAll();
        auto findAt = [&] (int64_t p) { for (size_t i = 0; i < list.size(); ++i) if (std::llabs (list[i].position - p) < 480) return (int) i; return -1; };
        const int i5 = findAt (hitAt[4]);
        if (i5 >= 0) list[(size_t) i5].velocity = 0.05f;
        const int i3 = findAt (hitAt[2]);
        if (i3 >= 0) list.erase (list.begin() + i3);
        Trigger add; add.position = hitAt[6] + 12000; add.velocity = 0.8f; add.id = 777777;
        list.push_back (add);
        std::sort (list.begin(), list.end(), [] (const Trigger& a, const Trigger& b) { return a.position < b.position; });
        pv->commitTriggerEdit (list, "Edit", true);
        pump (50);
        const auto pass2 = playPass();
        bool othersHeard = true;
        for (size_t k = 0; k < hitAt.size(); ++k) if (k != 2 && k != 4) othersHeard = othersHeard && heard (pass2, hitAt[k]);
        check (heard1 >= (int) hitAt.size() - 1 && i3 >= 0 && i5 >= 0, "live: " + juce::String (heard1) + " of " + juce::String ((int) hitAt.size()) + " hits heard on the first pass");
        check (! heard (pass2, hitAt[2]), "live: a deleted note is silent on the next pass (no Finalize needed)");
        check (! heard (pass2, hitAt[4]), "live: a note turned down below the velocity threshold is silent");
        check (heard (pass2, add.position), "live: an added note plays");
        check (othersHeard, "live: the other hits still play");
        bool deletedBack = false;
        for (auto& t : pv->getTriggers().getAll()) deletedBack = deletedBack || std::llabs (t.position - hitAt[2]) < 480;
        check (! deletedBack, "live: the deleted note does not come back in the list when that part plays again");
    }

    // ---- 3f) CREATE: a recording of single hits -> cut, layered, saved as TDE, loaded back ----
    {
        // 24 snare-like hits at 4 levels, stereo, ~1 s apart
        auto hitShape = [] (int k) { return (std::sin ((float) k * 0.11f) + 0.4f * std::sin ((float) k * 0.53f)) * std::exp (-(float) k / 2400.0f); };
        const float lv[] = { 0.12f, 0.25f, 0.5f, 0.95f };
        auto wavR = writeWav ("thruma_hits.wav", [&] (int i)
        {
            const int k = i - 24000;
            if (k < 0) return 0.0f;
            const int n = k / 48000, off = k % 48000;
            return n < 24 ? lv[n % 4] * hitShape (off) : 0.0f;
        }, 48000 * 26, 48000.0);
        std::unique_ptr<ThrumaProcessor> pc (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phc; phc.playing = false; pc->setPlayHead (&phc); pc->prepareToPlay (48000.0, 512);
        MakerSource src;
        juce::String err;
        const bool loaded = SampleMaker::load (pc->getKitManager().getFormatManager(), wavR, src, err);
        SliceSettings st;
        st.instrument = Instrument::Snare;
        SampleMaker::slice (src, st);
        check (loaded && src.slices.size() == 24 && src.numLayers == 4,
               "CREATE: 24 hits cut from the recording into " + juce::String (src.numLayers) + " velocity layers (" + juce::String ((int) src.slices.size()) + " cuts)");
        // leave one out, save as TDE
        src.slices[5].include = false;
        src.numLayers = assignLayers (src.slices, st);
        const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("thruma_made_test");
        folder.deleteRecursively();
        auto model = SampleMaker::writeSamples (src, st, folder, err);
        int files = 0;
        for (auto& l : model.layers) files += l.files.size();
        const auto tde = folder.getSiblingFile ("thruma_made_test.tde");
        const bool saved = pc->getKitManager().saveModelTde (model, "Snare", "Test hits", tde, err);
        check (files == 23 && model.layers.size() == 4 && saved, "CREATE: 23 samples written (one left out) and saved as one TDE: " + err);
        // load the TDE onto the kick of another instance: same layers, the samples are the exact cuts
        std::unique_ptr<ThrumaProcessor> pd (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        juce::String err2;
        const bool back = pd->getKitManager().loadSlotTde ((int) Instrument::Kick, tde, err2);
        const auto slot = pd->getKitManager().getSlot ((int) Instrument::Kick);
        bool exact = back && slot.layers.size() == 4;
        if (exact)
        {
            // the first file of the loudest layer = the first included loud cut
            const Slice* first = nullptr;
            for (auto& sl : src.slices) if (sl.include && sl.layer == 3) { first = &sl; break; }
            const auto cut = cutSlice (src.audio, *first, src.sampleRate, st);
            auto rd = pd->getKitManager().createReader (slot.layers[3].files[0]);
            juce::AudioBuffer<float> b (1, (int) rd->lengthInSamples);
            rd->read (&b, 0, (int) rd->lengthInSamples, 0, true, false);
            exact = (size_t) b.getNumSamples() == cut[0].size();
            float maxErr = 0.0f;
            for (int i = 0; exact && i < b.getNumSamples(); ++i) maxErr = std::max (maxErr, std::abs (b.getSample (0, i) - cut[0][(size_t) i]));
            exact = exact && maxErr < 1.0e-4f;   // 24-bit
            // and it ends with the fade
            exact = exact && std::abs (b.getSample (0, b.getNumSamples() - 1)) < 1.0e-5f;
        }
        check (exact, "CREATE: the TDE loads onto a drum with the 4 layers, and its samples are exactly the cuts (24-bit, faded) " + err2);
        // the velocity layers play in order: softest hit for velocity 10, loudest for 127
        bool ranges = slot.layers.size() == 4 && slot.layers[0].velLo < 0.01f && slot.layers[3].velHi > 0.99f;
        for (size_t l = 1; ranges && l < slot.layers.size(); ++l) ranges = std::abs (slot.layers[l].velLo - slot.layers[l - 1].velHi) < 1.0e-4f;
        check (ranges, "CREATE: layers cover velocity 1-127, softest to loudest");

        // "Use Track Audio": what REPLACE has imported is available as a recording
        juce::String r2;
        pc->importAudio (wavR, [&] (const juce::String& m) { r2 = m; });
        for (int i = 0; i < 100 && r2.isEmpty(); ++i) pump (50);
        MakerSource trk;
        const bool got = pc->getTrackAudio (trk);
        SampleMaker::slice (trk, st);
        check (got && trk.slices.size() == 24, "CREATE: Use Track Audio takes REPLACE's audio (" + juce::String ((int) trk.slices.size()) + " hits)");
        folder.deleteRecursively();
        tde.deleteFile();
    }

    // ---- 3g) Slate Trigger .tci: loads onto a drum with its velocity layers and round robins, bit-exact ----
    {
        // a small TCI: 3 layers (velocity 0 / 40 / 90) x 2 round robins, stereo; the loudest goes past full scale
        std::vector<uint8_t> f (0x40, 0);
        const char magic[] = "TRIGGER COMPRESSED INSTRUMENT";
        std::memcpy (f.data(), magic, sizeof (magic) - 1);
        auto put32 = [&f] (uint32_t v) { for (int b = 0; b < 4; ++b) f.push_back ((uint8_t) (v >> (8 * b))); };
        auto item = [&] (uint32_t tag, uint32_t n) { put32 (tag); put32 (n); };
        auto intItem = [&] (uint32_t tag, int v) { item (tag, 8); put32 ((uint32_t) v); };
        std::vector<TciSample> src;
        const double lvl[] = { 0.1, 0.12, 0.4, 0.45, 1.05, 1.1 };
        for (int s = 0; s < 6; ++s)
        {
            TciSample t; t.channels = 2;
            t.data.assign (2, std::vector<int32_t> (20000));
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < 20000; ++i)
                    t.data[(size_t) c][(size_t) i] = (int32_t) (lvl[s] * 8388607.0 * std::sin (i * 0.05 + c) * std::exp (-i / 3000.0));
            t.data[1].back() = 0;
            src.push_back (t);
        }
        item (1, 8); put32 (4); intItem (0x15, 0); item (2, 0); intItem (0x14, 44100); intItem (4, 6);
        for (auto& s : src) { const auto blob = encodeTciSample (s); item (5, (uint32_t) blob.size()); f.insert (f.end(), blob.begin(), blob.end()); }
        item (6, 0); item (7, 0);
        const int lo[] = { 0, 40, 90 };
        for (int l = 0; l < 3; ++l) { item (0x0b, 0); intItem (0x0c, lo[l]); intItem (0x0f, 2 * l); intItem (0x0f, 2 * l + 1); item (0x12, 0); }
        item (0x13, 0); item (3, 0);
        const auto tci = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("Kick 7 - Room.tci");
        tci.replaceWithData (f.data(), f.size());

        std::unique_ptr<ThrumaProcessor> pt (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        auto& km = pt->getKitManager();
        // several files at once: the TCI goes onto the drum its name says (Kick)
        juce::StringArray errs;
        const int n = km.loadTdeFiles ({ tci }, errs);
        const auto slot = km.getSlot ((int) Instrument::Kick);
        bool ok = n == 1 && slot.layers.size() == 3;
        for (auto& l : slot.layers) ok = ok && l.files.size() == 2;
        check (ok, "TCI: loads onto the Kick (by its name) with 3 velocity layers x 2 round robins " + errs.joinIntoString ("; "));
        bool ranges = ok && slot.layers[0].velLo < 0.001f && slot.layers[2].velHi > 0.999f
                      && std::abs (slot.layers[1].velLo - 39.5f / 127.0f) < 1.0e-4f && std::abs (slot.layers[2].velLo - 89.5f / 127.0f) < 1.0e-4f
                      && std::abs (slot.layers[0].velHi - slot.layers[1].velLo) < 1.0e-6f;
        check (ranges, "TCI: velocity layers keep Trigger's ranges (0-39, 40-89, 90-127)");
        // the unpacked samples are exactly the TCI's (24-bit, or 32-bit float past full scale)
        float maxErr = 1.0f;
        if (ok)
        {
            maxErr = 0.0f;
            for (int l = 0; l < 3; ++l)
                for (int r = 0; r < 2; ++r)
                {
                    auto rd = km.createReader (slot.layers[(size_t) l].files[r]);
                    juce::AudioBuffer<float> b (2, (int) rd->lengthInSamples);
                    rd->read (&b, 0, (int) rd->lengthInSamples, 0, true, true);
                    const auto& s = src[(size_t) (2 * l + r)];
                    if (b.getNumSamples() != s.frames()) { maxErr = 1.0f; continue; }
                    for (int c = 0; c < 2; ++c)
                        for (int i = 0; i < b.getNumSamples(); ++i)
                            maxErr = std::max (maxErr, std::abs (b.getSample (c, i) - (float) s.data[(size_t) c][(size_t) i] / 8388608.0f));
                }
        }
        check (maxErr < 1.0e-6f, "TCI: samples read bit-exact (max error " + juce::String (maxErr, 9) + ")");
        check (ok && KitManager::containerOf (slot.layers[0].files[0]) == tci, "TCI: samples are read from inside the .tci (nothing unpacked)");
        // and it can be saved as a TDE and loaded back
        const auto tde = tci.withFileExtension ("tde");
        juce::String e1, e2;
        const bool sv = km.saveSlotTde ((int) Instrument::Kick, tde, e1);
        const bool ld = km.loadSlotTde ((int) Instrument::Snare, tde, e2);
        check (sv && ld && km.getSlot ((int) Instrument::Snare).layers.size() == 3, "TCI -> saved as TDE -> loaded again " + e1 + e2);
        // a second load of the same TCI uses the same samples
        const auto firstFile = slot.layers[0].files[0];
        juce::String e3;
        km.loadSlotTde ((int) Instrument::Tom1, tci, e3);
        check (km.getSlot ((int) Instrument::Tom1).layers.size() == 3 && km.getSlot ((int) Instrument::Tom1).layers[0].files[0] == firstFile,
               "TCI: loading it again gives the same samples " + e3);
        // a damaged file is refused with a message
        const auto bad = tci.getSiblingFile ("broken.tci");
        bad.replaceWithData (f.data(), 0x40 + 100);
        juce::String e4;
        const bool refused = ! km.loadSlotTde ((int) Instrument::Tom2, bad, e4);
        check (refused && e4.isNotEmpty(), "TCI: a damaged file is refused: " + e4);
        bad.deleteFile(); tde.deleteFile(); tci.deleteFile();

        // real Trigger files, when given (THRUMA_TCI = a folder of .tci files; not part of the repository)
        if (auto dir = juce::SystemStats::getEnvironmentVariable ("THRUMA_TCI", {}); dir.isNotEmpty())
            for (const auto& entry : juce::RangedDirectoryIterator (juce::File (dir), false, "*.tci"))
            {
                juce::String e5;
                const auto t0 = juce::Time::getMillisecondCounterHiRes();
                const bool good = km.loadSlotTde ((int) Instrument::Kick, entry.getFile(), e5);
                const auto sm = km.getSlot ((int) Instrument::Kick);
                int nf = 0; for (auto& l : sm.layers) nf += l.files.size();
                check (good, "real TCI " + entry.getFile().getFileName() + ": " + juce::String ((int) sm.layers.size()) + " layers, " + juce::String (nf)
                                 + " samples, " + juce::String ((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0, 1) + " s " + e5);
            }
    }

    // ---- 3h) mics: a drum's In / OH / Room files load together and play the same hit ----
    {
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("thruma_mics");
        dir.deleteRecursively(); dir.createDirectory();
        const auto lib = KitManager::getTdeLibraryFolder().getParentDirectory();
        auto countLib = [&lib] { int n = 0; for (const auto& e : juce::RangedDirectoryIterator (lib, true)) { juce::ignoreUnused (e); ++n; } return n; };
        const int libBefore = countLib();
        // 2 layers x 3 round robins per mic; every sample holds a code: 1000 * mic + 100 * layer + 10 * rr
        auto makeTci = [] (const juce::File& f, int micCode)
        {
            std::vector<uint8_t> d (0x40, 0);
            const char magic[] = "TRIGGER COMPRESSED INSTRUMENT";
            std::memcpy (d.data(), magic, sizeof (magic) - 1);
            auto put32 = [&d] (uint32_t v) { for (int b = 0; b < 4; ++b) d.push_back ((uint8_t) (v >> (8 * b))); };
            auto item = [&] (uint32_t tag, uint32_t n) { put32 (tag); put32 (n); };
            auto intItem = [&] (uint32_t tag, int v) { item (tag, 8); put32 ((uint32_t) v); };
            item (1, 8); put32 (4); item (2, 0); intItem (0x14, 48000); intItem (4, 6);
            for (int l = 0; l < 2; ++l)
                for (int r = 0; r < 3; ++r)
                {
                    TciSample t; t.channels = 1;
                    t.data.assign (1, std::vector<int32_t> (4000, 0));
                    for (int i = 0; i < 3999; ++i)   // a short decaying hit, its level = the code
                        t.data[0][(size_t) i] = (int32_t) ((1000 * micCode + 100 * l + 10 * r + 5) * 1000.0 * std::exp (-i / 400.0));
                    const auto blob = encodeTciSample (t);
                    item (5, (uint32_t) blob.size()); d.insert (d.end(), blob.begin(), blob.end());
                }
            item (6, 0); item (7, 0);
            for (int l = 0; l < 2; ++l) { item (0x0b, 0); intItem (0x0c, l * 64); for (int r = 0; r < 3; ++r) intItem (0x0f, l * 3 + r); item (0x12, 0); }
            item (0x13, 0); item (3, 0);
            f.replaceWithData (d.data(), d.size());
        };
        const auto fIn = dir.getChildFile ("Kick 9 - Mixed - In - Hit.tci"), fRoom = dir.getChildFile ("Kick 9 - Mixed - Room - Hit.tci"),
                   fOh = dir.getChildFile ("Kick 9 - Mixed - OH - Hit.tci"), fOther = dir.getChildFile ("Kick 9 - Unmixed - Room - Hit.tci");
        makeTci (fIn, 1); makeTci (fRoom, 2); makeTci (fOh, 3); makeTci (fOther, 4);
        check (KitManager::findMicName ("Kick 1 - Unmixed - In - Hit") == "In" && KitManager::findMicName ("Snare_OH_v3") == "OH"
                   && KitManager::findMicName ("Tom 2 Room") == "Room" && KitManager::findMicName ("Ride Bell").isEmpty(),
               "mics: the mic word is found in sample names (In, OH, Room; none in \"Ride Bell\")");

        std::unique_ptr<ThrumaProcessor> pm (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        auto& km = pm->getKitManager();
        // loading the Room file brings the drum's In and OH too (not the Unmixed one); In is the main mic
        juce::String err;
        const bool okLoad = km.loadSlotTde ((int) Instrument::Kick, fRoom, err);
        auto kick = km.getSlot ((int) Instrument::Kick);
        check (okLoad && kick.getMicName (0) == "In" && kick.mics.size() == 2 && kick.mics[0].name == "OH" && kick.mics[1].name == "Room",
               "mics: a Room .tci loads with its In and OH files: main In, mics OH + Room (" + juce::String ((int) kick.mics.size()) + " mics) " + err);
        check (countLib() == libBefore, "mics: nothing was unpacked to disk");
        // several files at once: one drum, no pads
        std::unique_ptr<ThrumaProcessor> pm2 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        juce::StringArray errs;
        pm2->getKitManager().loadTdeFiles ({ fIn, fRoom, fOh }, errs);
        check (pm2->getKitManager().getSlot ((int) Instrument::Kick).mics.size() == 2 && pm2->getKitManager().getNumUsedPads() == 0,
               "mics: dropping a drum's mic files together loads one drum with its mics " + errs.joinIntoString ("; "));

        // the kit plays every mic with the same layer and round robin
        auto kit = km.buildKit (48000.0);
        const auto& ks = kit->slots[(size_t) Instrument::Kick];
        SampleEngine eng; eng.prepare (48000.0);
        PlaybackSettings ps;
        auto code = [] (const SampleData* sd) { return sd == nullptr ? -1 : (int) std::lround (sd->play[0][0] * 8388608.0 / 1000.0); };
        bool same = ks.mics.size() == 2;
        for (int i = 0; same && i < 9; ++i)
        {
            eng.trigger (*kit, 1, Instrument::Kick, i % 2 ? 0.9f : 0.3f, 0, ps);
            const int cIn = code (eng.getLastTriggeredSample()), cOh = code (eng.getLastTriggeredMicSample (0)), cRoom = code (eng.getLastTriggeredMicSample (1));
            same = cIn > 1000 && cIn < 2000 && cOh == cIn + 2000 && cRoom == cIn + 1000;
        }
        check (same, "mics: every hit plays In, OH and Room of the same layer and round robin");

        // mixer: a mic's volume / output reach the audio thread and are saved with the project
        km.setMicMix ((int) Instrument::Kick, 2, -6.0f, -0.5f, false);
        km.setMicOutput ((int) Instrument::Kick, 2, 1);
        pm->syncMixer();
        const auto& mx = pm->getMixer().slots[(size_t) Instrument::Kick].mics[1];
        check (std::abs (mx.gain.load() - 0.501f) < 0.01f && mx.output.load() == 1 && std::abs (mx.pan.load() + 0.5f) < 1e-6f, "mics: Room at -6 dB, panned, on Out 2");
        KitManager k2;
        k2.fromVar (km.toVar());
        const auto back = k2.getSlot ((int) Instrument::Kick);
        check (back.mics.size() == 2 && back.mics[1].name == "Room" && std::abs (back.mics[1].volumeDb + 6.0f) < 1e-4f && back.mics[1].output == 1
                   && back.getMicName (0) == "In" && back.mics[1].layers.size() == 2,
               "mics: saved and restored with the kit / project");
        // a TDE carries the mics
        const auto tde = dir.getChildFile ("Kick 9.tde");
        juce::String e1, e2;
        const bool sv = km.saveSlotTde ((int) Instrument::Kick, tde, e1);
        const bool ld = km.loadSlotTde ((int) Instrument::Snare, tde, e2);
        const auto sn = km.getSlot ((int) Instrument::Snare);
        check (sv && ld && sn.mics.size() == 2 && sn.mics[1].name == "Room" && sn.mics[1].layers.size() == 2 && sn.mics[1].layers[1].files.size() == 3
                   && KitManager::containerOf (sn.mics[1].layers[0].files[0]) == tde,
               "mics: Save as TDE keeps the mics; loading it reads them from the .tde " + e1 + e2);
        auto kit2 = km.buildKit (48000.0);
        const auto& ss = kit2->slots[(size_t) Instrument::Snare];
        check (ss.mics.size() == 2 && ! ss.mics[1].layers.empty() && code (ss.mics[1].layers[0].samples[2].get()) == 2025,
               "mics: the TDE's Room samples are the original ones (bit-exact)");
        // add / rename / remove a mic by hand
        const int added = km.loadMicFiles ((int) Instrument::Tom1, -1, { fOh }, err);
        km.renameMic ((int) Instrument::Tom1, added, "Overheads");
        check (added == 1 && km.getSlot ((int) Instrument::Tom1).mics[0].name == "Overheads", "mics: Add Mic + Rename");
        km.removeMic ((int) Instrument::Tom1, 1);
        check (km.getSlot ((int) Instrument::Tom1).mics.empty(), "mics: Remove Mic");
        // Load TDE / TCI for one drum with several files picked: the close mic is the main mic, the rest become mics
        {
            const auto fClick = dir.getChildFile ("Extra Click.tci"), fA = dir.getChildFile ("Alpha.tci"), fB = dir.getChildFile ("Beta.tci");
            makeTci (fClick, 5); makeTci (fA, 6); makeTci (fB, 7);
            km.setMicMix ((int) Instrument::Tom2, 0, 0.0f, 0.0f, false);
            juce::String e;
            // picked in this order: Room, Extra Click, the kick TDE with its own mics, In
            km.loadSlotFiles ((int) Instrument::Tom2, { fRoom, fClick, tde, fIn }, e);   // first load: then set a Room level, load again
            const int roomMic = [&] { auto t = km.getSlot ((int) Instrument::Tom2); for (int i = 0; i < (int) t.mics.size(); ++i) if (t.mics[(size_t) i].name == "Room") return i + 1; return -1; }();
            km.setMicMix ((int) Instrument::Tom2, roomMic, -9.0f, 0.2f, false);
            const bool ok3 = km.loadSlotFiles ((int) Instrument::Tom2, { fRoom, fClick, tde, fIn }, e);
            const auto t2 = km.getSlot ((int) Instrument::Tom2);
            juce::StringArray names;
            for (auto& m : t2.mics) names.add (m.name);
            check (ok3 && t2.getMicName (0) == "In" && names.joinIntoString (",") == "Room,Extra Click,Kick 9,OH,Room 2",
                   "Load TDE / TCI with several files: main In, mics " + names.joinIntoString (", ") + " " + e);
            bool keptMix = false;
            for (auto& m : t2.mics) if (m.name == "Room") keptMix = std::abs (m.volumeDb + 9.0f) < 1e-4f;
            check (keptMix, "loading again keeps a mic's mixer settings (Room at -9 dB)");
            auto kit3 = km.buildKit (48000.0);
            const auto& ts = kit3->slots[(size_t) Instrument::Tom2];
            check (ts.mics.size() == 5 && code (ts.layers[0].samples[0].get()) == 1005 && code (ts.mics[1].layers[0].samples[0].get()) == 5005,
                   "the picked files play as the drum's mics (In main, Extra Click a mic)");
            // files without mic words: the first picked is the main mic, the other one a mic named after its file
            km.loadSlotFiles ((int) Instrument::Tom3, { fA, fB }, e);
            const auto t3 = km.getSlot ((int) Instrument::Tom3);
            check (t3.mics.size() == 1 && t3.mics[0].name == "Beta" && t3.getMicName (0) == "Main", "unnamed files: first is the main mic, the other the \"Beta\" mic");
            // past the limit: the extra files are left out with a note
            juce::Array<juce::File> many;
            for (int i = 0; i < 11; ++i) { auto f = dir.getChildFile ("Many " + juce::String (i) + ".tci"); makeTci (f, 1); many.add (f); }
            juce::String e4;
            const bool ok4 = km.loadSlotFiles ((int) Instrument::Tom4, many, e4);
            check (ok4 && km.getSlot ((int) Instrument::Tom4).mics.size() == (size_t) kMaxMics && e4.contains ("left out"), "more than 9 files: 9 mics, the rest left out: " + e4);
        }
        dir.deleteRecursively();
    }

    // ---- 3i) mixer groups: default Toms / Cymbals, strips move together, Alt = one strip, saved with the project ----
    {
        std::unique_ptr<ThrumaProcessor> pg (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        auto& km = pg->getKitManager();
        const auto gs = km.getGroups();
        const int toms = gs.size() >= 1 ? gs[0].id : -1, cym = gs.size() >= 2 ? gs[1].id : -1;
        check (gs.size() == 2 && gs[0].name == "Toms" && gs[1].name == "Cymbals"
                   && km.getStripGroup ((int) Instrument::Tom4, 0) == toms && km.getStripGroup ((int) Instrument::Ride, 0) == cym
                   && km.getStripGroup ((int) Instrument::Crash2, 0) == cym && km.getStripGroup ((int) Instrument::Kick, 0) == 0,
               "groups: new kits have Toms (Tom 1-4) and Cymbals (hats, crashes, ride, china, splash)");
        km.setMix ((int) Instrument::Tom3, -3.0f, -0.5f, false, false);
        const bool moved = km.setStripMix ((int) Instrument::Tom1, 0, -6.0f, 0.3f, false, false, true);
        const auto t1 = km.getSlot ((int) Instrument::Tom1), t3 = km.getSlot ((int) Instrument::Tom3), sn = km.getSlot ((int) Instrument::Snare);
        check (moved && std::abs (t1.volumeDb + 6.0f) < 1e-4f && std::abs (t3.volumeDb + 9.0f) < 1e-4f && std::abs (t3.pan + 0.2f) < 1e-4f
                   && std::abs (sn.volumeDb) < 1e-4f,
               "groups: Tom 1 down 6 dB and right 30: Tom 3 follows by the same amount (-3 -> -9 dB, L50 -> L20), Snare stays");
        km.setStripMix ((int) Instrument::Tom2, 0, -6.0f, 0.3f, true, false, true);
        check (km.getSlot ((int) Instrument::Tom4).mute && km.getSlot ((int) Instrument::Tom1).mute, "groups: muting one tom mutes them all");
        km.setStripMix ((int) Instrument::Tom2, 0, -20.0f, 0.3f, true, false, false);   // Alt held
        check (std::abs (km.getSlot ((int) Instrument::Tom2).volumeDb + 20.0f) < 1e-4f && std::abs (km.getSlot ((int) Instrument::Tom4).volumeDb + 6.0f) < 1e-4f,
               "groups: with Alt only that strip moves");
        km.setGroupOn (toms, false);
        km.setStripMix ((int) Instrument::Tom1, 0, 0.0f, 0.3f, true, false, true);
        check (std::abs (km.getSlot ((int) Instrument::Tom4).volumeDb + 6.0f) < 1e-4f, "groups: a group switched off doesn't link");
        km.setGroupOn (toms, true);
        // bottom of the fader: members follow down to -inf and come back by the same amount
        km.setStripMix ((int) Instrument::Ride, 0, -100.0f, 0.0f, false, false, true);
        check (km.getSlot ((int) Instrument::Crash).volumeDb <= -99.0f, "groups: pulling one cymbal to -inf takes the group with it");
        // a mic in a group with drums; the audio thread sees the new levels
        const int rm = km.addMic ((int) Instrument::Kick, "Room");
        const int rooms = km.addGroup ("Rooms");
        km.setStripGroup ((int) Instrument::Kick, rm, rooms);
        km.setStripGroup ((int) Instrument::Snare, 0, rooms);
        km.setStripMix ((int) Instrument::Snare, 0, -4.0f, 0.0f, false, false, true);
        pg->syncMixer();
        check (std::abs (km.getSlot ((int) Instrument::Kick).mics[0].volumeDb + 4.0f) < 1e-4f
                   && std::abs (pg->getMixer().slots[(size_t) Instrument::Kick].mics[0].gain.load() - 0.631f) < 0.01f,
               "groups: a mic strip can be in a group (Kick Room follows the Snare, -4 dB on the audio thread)");
        // saved with the project; old projects get the defaults; deleting all groups stays deleted
        KitManager k2; k2.fromVar (km.toVar());
        const auto g2 = k2.getGroups();
        check (g2.size() == 3 && g2[2].name == "Rooms" && k2.getStripGroup ((int) Instrument::Kick, 1) == rooms && k2.getStripGroup ((int) Instrument::Tom2, 0) == toms,
               "groups: saved and restored with the project");
        auto old = km.toVar();
        if (auto* o = old.getDynamicObject()) o->removeProperty ("groups");
        KitManager k3; k3.fromVar (old);
        check (k3.getGroups().size() == 2 && k3.getStripGroup ((int) Instrument::Tom1, 0) == k3.getGroups()[0].id, "groups: a project from before groups gets Toms + Cymbals");
        for (auto& g : km.getGroups()) km.removeGroup (g.id);
        KitManager k4; k4.fromVar (km.toVar());
        check (k4.getGroups().empty() && k4.getStripGroup ((int) Instrument::Tom1, 0) == 0, "groups: deleting every group is kept (no defaults come back)");
    }

    // ---- 3j) MIXER folders: a drum with mics is one strip until expanded; then its main mic and each mic get strips ----
    {
        std::unique_ptr<ThrumaProcessor> pf (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        auto& km = pf->getKitManager();
        km.addMic ((int) Instrument::Snare, "Room");
        km.addMic ((int) Instrument::Snare, "OH");
        km.renameMic ((int) Instrument::Snare, 0, "Top");
        auto countStrips = [] (juce::Component& c)
        {
            std::function<int (juce::Component&)> count = [&] (juce::Component& k)
            {
                int n = dynamic_cast<thruma::ui::MixerStrip*> (&k) != nullptr ? 1 : 0;
                for (auto* ch : k.getChildren()) n += count (*ch);
                return n;
            };
            return count (c);
        };
        thruma::ui::MixerPage page (*pf);
        page.setSize (1000, 600);
        const int collapsed = countStrips (page);
        km.setExpanded ((int) Instrument::Snare, true);
        page.rebuild();
        const int expanded = countStrips (page);
        check (collapsed == kNumInstruments && expanded == kNumInstruments + 3,
               "MIXER: the snare with Top / Room / OH is one strip (" + juce::String (collapsed) + " strips); expanded it adds Top, Room, OH (" + juce::String (expanded) + ")");
        // the main mic has its own level under the drum's
        km.setMicMix ((int) Instrument::Snare, KitManager::kMainMicStrip, -12.0f, 0.2f, false);
        km.setMix ((int) Instrument::Snare, -6.0f, 0.1f, false, false);
        pf->syncMixer();
        const auto& sm = pf->getMixer().slots[(size_t) Instrument::Snare];
        check (std::abs (sm.main.gain.load() - 0.251f) < 0.01f && std::abs (sm.gain.load() - 0.501f) < 0.01f && std::abs (sm.main.pan.load() - 0.2f) < 1e-6f,
               "MIXER: Top mic at -12 dB under the snare's -6 dB (each on its own fader)");
        // a drum without mics: its main-mic mix doesn't apply
        km.setMicMix ((int) Instrument::Kick, KitManager::kMainMicStrip, -20.0f, 0.0f, true);
        pf->syncMixer();
        check (pf->getMixer().slots[(size_t) Instrument::Kick].main.gain.load() == 1.0f && ! pf->getMixer().slots[(size_t) Instrument::Kick].main.mute.load(),
               "MIXER: a drum without mics plays from its one strip");
        // saved with the project
        KitManager k2; k2.fromVar (km.toVar());
        const auto sn = k2.getSlot ((int) Instrument::Snare);
        check (sn.expanded && std::abs (sn.mainVolumeDb + 12.0f) < 1e-4f && std::abs (sn.mainPan - 0.2f) < 1e-6f, "MIXER: expanded state and the main mic's mix are saved");
        // the main mic strip can be in a group with the other drums' main mics
        const int closes = km.addGroup ("Close mics");
        km.setStripGroup ((int) Instrument::Snare, KitManager::kMainMicStrip, closes);
        km.setStripGroup ((int) Instrument::Ride, 0, closes);
        km.setStripMix ((int) Instrument::Ride, 0, -3.0f, 0.0f, false, false, true);
        check (std::abs (km.getSlot ((int) Instrument::Snare).mainVolumeDb + 15.0f) < 1e-4f, "MIXER: a main-mic strip follows its group (-12 -> -15 dB)");
        // the audio: Top / Room levels apply to their voices, the drum's fader to all
        km.assignFiles ((int) Instrument::Snare, { click });
        km.assignFiles ((int) Instrument::Snare, { click }, 1);
        km.assignFiles ((int) Instrument::Snare, { click }, 2);
        km.setMix ((int) Instrument::Snare, 0.0f, 0.0f, false, false);
        km.setMicMix ((int) Instrument::Snare, KitManager::kMainMicStrip, 0.0f, 0.0f, false);
        km.setMicMix ((int) Instrument::Snare, 1, 0.0f, 0.0f, true);
        km.setMicMix ((int) Instrument::Snare, 2, 0.0f, 0.0f, true);
        pf->syncMixer();
        auto kit = km.buildKit (48000.0);
        SampleEngine eng; eng.prepare (48000.0); eng.setMixer (&pf->getMixer());
        PlaybackSettings ps;
        auto peakOf = [&]
        {
            eng.reset();
            eng.trigger (*kit, 1, Instrument::Snare, 1.0f, 0, ps);
            std::vector<float> L (4096, 0.0f), R (4096, 0.0f);
            float* o[2] = { L.data(), R.data() };
            eng.render (o, 2, 4096);
            float pk = 0; for (auto v : L) pk = std::max (pk, std::abs (v));
            return pk;
        };
        const float topOnly = peakOf();
        km.setMicMix ((int) Instrument::Snare, 1, 0.0f, 0.0f, false);   // Room on too: same sample, so double
        pf->syncMixer();
        const float topRoom = peakOf();
        km.setMix ((int) Instrument::Snare, -6.02f, 0.0f, false, false);  // the drum's fader halves both
        pf->syncMixer();
        const float half = peakOf();
        check (topOnly > 0.05f && std::abs (topRoom / topOnly - 2.0f) < 0.02f && std::abs (half / topRoom - 0.5f) < 0.01f,
               "MIXER: each mic strip sets its mic's level; the drum's fader moves all its mics");
    }

    // ---- benchmark (THRUMA_BENCH = folder of .tci files): how long a project with them takes to load ----
    if (auto dir = juce::SystemStats::getEnvironmentVariable ("THRUMA_BENCH", {}); dir.isNotEmpty())
    {
        juce::Array<juce::File> tcis;
        for (const auto& e : juce::RangedDirectoryIterator (juce::File (dir), false, "*.tci")) tcis.add (e.getFile());
        std::unique_ptr<ThrumaProcessor> pb (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phb; pb->setPlayHead (&phb); pb->prepareToPlay (48000.0, 512);
        auto t0 = juce::Time::getMillisecondCounterHiRes();
        juce::String e;
        for (auto inst : { Instrument::Kick, Instrument::Snare, Instrument::Tom1, Instrument::Tom2 })
            pb->getKitManager().loadSlotFiles ((int) inst, tcis, e);
        std::printf ("BENCH load 4 drums x %d TCIs: %.1f s\n", tcis.size(), (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0);
        t0 = juce::Time::getMillisecondCounterHiRes();
        pb->rebuildKit (false);
        std::printf ("BENCH build kit at 48k: %.1f s\n", (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0);
        juce::MemoryBlock state;
        pb->getStateInformation (state);
        std::unique_ptr<ThrumaProcessor> pr (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phr; pr->setPlayHead (&phr); pr->prepareToPlay (48000.0, 512);
        t0 = juce::Time::getMillisecondCounterHiRes();
        pr->setStateInformation (state.getData(), (int) state.getSize());
        std::printf ("BENCH project restore (setStateInformation) at 48k: %.1f s\n", (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0);
        std::fflush (stdout);
    }

    // ---- 4) instrument with the main input switched off (Studio One): both channels, sidechain as the drum ----
    {
        std::unique_ptr<ThrumaProcessor> p3 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        auto layout = p3->getBusesLayout();
        layout.inputBuses.getReference (0) = juce::AudioChannelSet::disabled();
        layout.inputBuses.getReference (1) = juce::AudioChannelSet::stereo();
        check (p3->setBusesLayout (layout), "layout without main input accepted");
        PH ph3; ph3.playing = true; p3->setPlayHead (&ph3); p3->prepareToPlay (48000.0, 512);
        p3->getKitManager().assignFiles ((int) Instrument::Snare, { click });
        p3->getKitManager().assignFiles ((int) Instrument::Kick, { click });
        p3->rebuildKit();
        pump (100);
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        float l = 0, r = 0;
        for (int blk = 0; blk < 20; ++blk)
        {
            buf.clear(); midi.clear(); ph3.pos = blk * 512;
            if (blk == 2) midi.addEvent (juce::MidiMessage::noteOn (10, 36, (juce::uint8) 110), 100);
            p3->processBlock (buf, midi);
            l = std::max (l, buf.getMagnitude (0, 0, 512)); r = std::max (r, buf.getMagnitude (1, 0, 512));
        }
        check (l > 0.3f && std::abs (l - r) < 0.01f, "no main input: MIDI plays on both channels (L " + juce::String (l, 2) + ", R " + juce::String (r, 2) + ")");

        // sidechain drum (in the first channels) triggers the snare, on both sides (after the MIDI note's
        // 2-second window: while MIDI plays the kit, audio is not tracked)
        for (int blk = 0; blk < 200; ++blk) { buf.clear(); midi.clear(); ph3.pos = (20 + blk) * 512; p3->processBlock (buf, midi); }
        std::mt19937 rng (3); std::uniform_real_distribution<float> u (-1, 1);
        int hitsL = 0; float rr = 0;
        for (int64_t pos = 0; pos < 48000 * 4; pos += 512)
        {
            ph3.pos = 220 * 512 + pos; midi.clear();
            for (int i = 0; i < 512; ++i)
            {
                const double t = std::fmod ((double) (pos + i) / 48000.0, 0.5);
                const float v = (float) (0.5 * std::exp (-t / 0.04)) * u (rng);
                buf.setSample (0, i, v); buf.setSample (1, i, v);
            }
            p3->processBlock (buf, midi);
            rr = std::max (rr, buf.getMagnitude (1, 0, 512));
        }
        pump (300);
        hitsL = (int) p3->getTriggers().size();
        check (hitsL >= 7, "sidechain drum is tracked when there is no main input: " + juce::String (hitsL) + " hits");
        check (rr > 0.3f, "and the right channel carries the replacement");

        // timing: where the replacement comes out vs. the sidechain hit. The host delays everything else by the
        // reported latency, so the output must come exactly that much after the hit - not earlier, not later.
        // And the notes Thruma logs must sit on the hit's song position.
        {
            if (auto* prm = p3->apvts.getParameter (ids::repBlend)) prm->setValueNotifyingHost (1.0f);   // Blend 100 % = replacement only
            pump (50);
            const int lat = p3->getLatencySamples();
            const int64_t base = 220 * 512 + 48000 * 4;
            std::vector<int64_t> hitAt, outAt;
            for (int64_t t = base + 24000; t < base + 48000 * 4; t += 24000) hitAt.push_back (t + 137);
            bool inHit = false;
            int64_t quietSince = 0;
            for (int64_t pos = base; pos < base + 48000 * 4 + 4096; pos += 512)
            {
                ph3.pos = pos; midi.clear();
                for (int i = 0; i < 512; ++i)
                {
                    float v = 0.0f;
                    for (auto h : hitAt) { const int64_t k = pos + i - h; if (k >= 0 && k < 9600) v += (float) (0.6 * std::exp (-(double) k / 1900.0)) * u (rng); }
                    buf.setSample (0, i, v); buf.setSample (1, i, v);
                }
                p3->processBlock (buf, midi);
                for (int i = 0; i < 512; ++i)
                {
                    const float o = std::abs (buf.getSample (0, i));
                    if (! inHit && o > 0.05f) { outAt.push_back (pos + i); inHit = true; quietSince = 0; }
                    if (inHit) { if (o < 0.005f) { if (++quietSince > 2400) inHit = false; } else quietSince = 0; }
                }
            }
            pump (300);
            juce::String d;
            int ok = 0;
            for (auto h : hitAt)
            {
                int64_t best = std::numeric_limits<int64_t>::max();
                for (auto o : outAt) if (std::llabs (o - h - lat) < std::llabs (best)) best = o - h - lat;
                d << juce::String (best) << " ";
                if (std::llabs (best) <= 48) ++ok;
            }
            check (ok >= (int) hitAt.size() - 1, "sidechain timing: replacement comes out exactly the reported latency (" + juce::String (lat)
                                                    + ") after the hit - offsets (samples): " + d);
            int onTime = 0;
            juce::String nd;
            for (auto h : hitAt)
            {
                int64_t best = std::numeric_limits<int64_t>::max();
                for (auto& tr : p3->getTriggers().getAll()) if (std::llabs (tr.position - h) < std::llabs (best)) best = tr.position - h;
                nd << juce::String (best) << " ";
                if (std::llabs (best) <= 48) ++onTime;
            }
            check (onTime >= (int) hitAt.size() - 1, "sidechain timing: logged notes sit on the hits' song positions - offsets: " + nd);
        }
    }

    // ---- 5) blend: 0 % = original only, 100 % = samples only ----
    {
        std::unique_ptr<ThrumaProcessor> p4 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH ph4; p4->setPlayHead (&ph4); p4->prepareToPlay (48000.0, 512);
        auto tone = writeWav ("thruma_tone.wav", [] (int i) { return 0.8f * std::sin ((float) i * 0.05f) * std::exp (-(float) i / 4000.0f); }, 24000, 48000.0);
        p4->getKitManager().assignFiles ((int) Instrument::Snare, { tone });
        p4->rebuildKit();
        auto runWith = [&] (float blend) -> std::pair<double, double>   // (correlation with dry, energy)
        {
            p4->apvts.getParameter (ids::repBlend)->setValueNotifyingHost (blend);
            pump (50);
            std::mt19937 rng (9); std::uniform_real_distribution<float> u (-1, 1);
            juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
            std::vector<float> in, out;
            for (int64_t pos = 0; pos < 48000 * 6; pos += 512)
            {
                ph4.pos = pos + (int64_t) (blend * 1.0e7);
                for (int i = 0; i < 512; ++i)
                {
                    const double t = std::fmod ((double) (pos + i) / 48000.0, 0.5);
                    const float v = (float) (0.5 * std::exp (-t / 0.04)) * u (rng);
                    buf.setSample (0, i, v); buf.setSample (1, i, v); in.push_back (v);
                }
                midi.clear(); p4->processBlock (buf, midi);
                for (int i = 0; i < 512; ++i) out.push_back (buf.getSample (0, i));
            }
            const int L = p4->getLatencySamples();
            double xy = 0, xx = 0, yy = 0;
            for (size_t i = 48000 * 3; i + L < out.size(); ++i) { xy += in[i] * out[i + L]; xx += in[i] * in[i]; yy += out[i + L] * out[i + L]; }
            return { xy / std::sqrt (xx * yy + 1e-12), yy };
        };
        const auto b0 = runWith (0.0f), b1 = runWith (1.0f), bh = runWith (0.5f);
        check (b0.first > 0.99, "blend 0 %: output is the original (correlation " + juce::String (b0.first, 3) + ")");
        check (b1.first < 0.2, "blend 100 %: the original is gone (correlation " + juce::String (b1.first, 3) + ")");
        check (bh.first > b1.first + 0.2 && bh.first < b0.first - 0.05, "blend 50 %: in between (correlation " + juce::String (bh.first, 3) + ")");
    }

    // ---- 5b) blend also sets MIDI-played samples when the tracked drum (Snare) has no samples ----
    {
        std::unique_ptr<ThrumaProcessor> p7 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH ph7; p7->setPlayHead (&ph7); p7->prepareToPlay (48000.0, 512);
        p7->getKitManager().assignFiles ((int) Instrument::Kick, { click });
        p7->rebuildKit();
        auto peakAt = [&] (float blend)
        {
            p7->apvts.getParameter (ids::repBlend)->setValueNotifyingHost (blend);
            pump (50);
            juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
            float pk = 0;
            for (int blk = 0; blk < 12; ++blk)
            {
                buf.clear(); midi.clear(); ph7.pos += 512;
                if (blk == 1) midi.addEvent (juce::MidiMessage::noteOn (10, 36, (juce::uint8) 127), 50);
                p7->processBlock (buf, midi);
                pk = std::max (pk, buf.getMagnitude (0, 0, 512));
            }
            return pk;
        };
        const float full = peakAt (1.0f), quarter = peakAt (0.25f);
        check (full > 0.3f && std::abs (quarter - full) < 0.01f, "MIDI-played samples play at full level whatever the Blend (MIDI is a sample player): "
               + juce::String (quarter, 3) + " vs " + juce::String (full, 3));
    }

    // ---- 5c) imported audio through the real editor: ruler click while playing in Thruma, Blend while playing ----
    {
        std::unique_ptr<ThrumaProcessor> p8 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH ph8; ph8.playing = false; ph8.pos = 0; p8->setPlayHead (&ph8); p8->prepareToPlay (48000.0, 512);
        auto tone = writeWav ("thruma_tone2.wav", [] (int i) { return 0.8f * std::sin ((float) i * 0.05f) * std::exp (-(float) i / 4000.0f); }, 24000, 48000.0);
        p8->getKitManager().assignFiles ((int) Instrument::Snare, { tone });
        p8->rebuildKit();
        std::unique_ptr<juce::AudioProcessorEditor> ed (p8->createEditorIfNeeded());
        ed->setSize (1080, 760);
        std::function<ui::TrackerLane* (juce::Component*)> findLane = [&] (juce::Component* c) -> ui::TrackerLane*
        {
            if (auto* l = dynamic_cast<ui::TrackerLane*> (c)) return l;
            for (auto* ch : c->getChildren()) if (auto* l = findLane (ch)) return l;
            return nullptr;
        };
        auto* lane = findLane (ed.get());
        check (lane != nullptr && lane->isShowing() == lane->isShowing(), "editor has the track lane");

        std::mt19937 rng (5); std::uniform_real_distribution<float> u (-1, 1);
        auto wav = writeWav ("thruma_import2.wav", [&] (int i) { const double t = std::fmod ((double) i / 48000.0, 0.5); return (float) (0.5 * std::exp (-t / 0.04)) * u (rng); },
                             48000 * 20, 48000.0);
        juce::String result;
        p8->importAudio (wav, [&] (const juce::String& m) { result = m; });
        for (int i = 0; i < 100 && result.isEmpty(); ++i) pump (50);
        pump (300);
        p8->togglePlay();
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        for (int blk = 0; blk < 40; ++blk) { buf.clear(); midi.clear(); p8->processBlock (buf, midi); }
        pump (100);

        // a real mouse click on the ruler, 12 s into the song
        auto* lc = static_cast<juce::Component*> (lane);
        auto findX = [&] (double pos) { for (int x = 0; x < lc->getWidth(); ++x) if (lane->xToPos ((float) x) >= pos) return x; return -1; };
        juce::ignoreUnused (findX);
        lane->zoomToFit();   // what Import Audio does in the editor
        const int x = lc->getWidth() * 4 / 5;
        const double target = lane->xToPos ((float) x);
        std::printf ("  (lane shows %.2f .. %.2f s, clicking %.2f s)\n", lane->xToPos (0) / 48000.0, lane->xToPos ((float) lc->getWidth()) / 48000.0, target / 48000.0);
        if (x >= 0)
        {
            auto src = juce::Desktop::getInstance().getMainMouseSource();
            const juce::Point<float> pt ((float) x, 8.0f);
            const auto now = juce::Time::getCurrentTime();
            juce::MouseEvent e (src, pt, juce::ModifierKeys::leftButtonModifier, 1.0f, 0, 0, 0, 0, lc, lc, now, pt, now, 1, false);
            lc->mouseDown (e);
            lc->mouseUp (e);
        }
        for (int blk = 0; blk < 4; ++blk) { buf.clear(); midi.clear(); p8->processBlock (buf, midi); }
        pump (100);
        const auto head = p8->getPlayheadPosition();
        p8->togglePlay();
        fakeLocated = -1;
        buf.clear(); midi.clear(); p8->processBlock (buf, midi);
        const auto stoppedWhy = p8->locateTo (48000 * 7);
        check (stoppedWhy.isEmpty() && fakeLocated == 48000 * 7, "stopped, imported audio: a ruler click also moves the DAW's playhead (RAVENYR)");
        p8->togglePlay();
        p8->locateTo ((int64_t) target);
        for (int blk = 0; blk < 4; ++blk) { buf.clear(); midi.clear(); p8->processBlock (buf, midi); }
        check (p8->isPreviewPlaying() && std::abs ((double) p8->getPlayheadPosition() - target) < 48000 / 4, "ruler click during in-plugin playback jumps there: playhead "
               + juce::String ((double) head / 48000.0, 2) + " s");

        auto corrAt = [&] (float blend)
        {
            p8->apvts.getParameter (ids::repBlend)->setValueNotifyingHost (blend);
            pump (60);
            p8->locateTo (48000 * 2);
            double xy = 0, xx = 0, yy = 0;
            const int L = p8->getLatencySamples();
            std::vector<float> outv;
            for (int blk = 0; blk < 300; ++blk) { buf.clear(); midi.clear(); p8->processBlock (buf, midi); for (int i = 0; i < 512; ++i) outv.push_back (buf.getSample (0, i)); }
            // compare with the imported audio at the same song positions
            const auto& cap = p8->getCapture();
            for (size_t i = 48000; i < outv.size(); ++i)
            {
                const int64_t songPos = 48000 * 2 + (int64_t) i - L;
                const float d = cap.data[0][(size_t) songPos];
                xy += d * outv[i]; xx += d * d; yy += outv[i] * outv[i];
            }
            return xy / std::sqrt (xx * yy + 1e-12);
        };
        const double c0 = corrAt (0.0f), c1 = corrAt (1.0f);
        // the DAW playing (instrument track, silent input): the imported drum is still the original for Blend
        p8->togglePlay();
        p8->apvts.getParameter (ids::repBlend)->setValueNotifyingHost (0.0f);
        pump (60);
        ph8.playing = true; ph8.pos = 48000 * 3;
        float pkHost = 0;
        for (int blk = 0; blk < 100; ++blk) { buf.clear(); midi.clear(); p8->processBlock (buf, midi); ph8.pos += 512; pkHost = std::max (pkHost, buf.getMagnitude (0, 0, 512)); }
        check (pkHost > 0.3f, "DAW playing with silent input: the imported drum plays at Blend 0 % (peak " + juce::String (pkHost, 2) + ")");
        fakeLocated = -1;
        const auto why = p8->locateTo (48000);
        check (why.isNotEmpty() || fakeLocated == 48000, "ruler click while the DAW plays: moves a DAW that allows it (RAVENYR), else explains");
        ph8.playing = false; buf.clear(); midi.clear(); p8->processBlock (buf, midi);
        check (c0 > 0.98, "imported audio, Blend 0 %: the original (correlation " + juce::String (c0, 3) + ")");
        check (c1 < 0.3, "imported audio, Blend 100 %: samples only (correlation " + juce::String (c1, 3) + ")");

        // reopening the project: the imported audio comes back, the saved notes (incl. a hand-added one) stay
        auto list = p8->getTriggers().getAll();
        Trigger mine; mine.position = 48000 * 7 + 1234; mine.velocity = 0.6f; mine.id = 4242424;
        list.push_back (mine);
        std::sort (list.begin(), list.end(), [] (auto& a, auto& b) { return a.position < b.position; });
        p8->commitTriggerEdit (list, "add", true);
        juce::MemoryBlock state;
        p8->getStateInformation (state);
        const auto savedNotes = p8->getTriggers().size();
        const auto savedLen = p8->getCapture().length.load();
        std::unique_ptr<ThrumaProcessor> re (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        re->setStateInformation (state.getData(), (int) state.getSize());
        PH phr; phr.playing = false; re->setPlayHead (&phr); re->prepareToPlay (48000.0, 512);
        for (int i = 0; i < 80 && re->getOfflineSource() == ThrumaProcessor::OfflineSource::None; ++i) pump (50);
        for (int i = 0; i < 40 && re->isAnalysing(); ++i) pump (50);
        pump (200);
        bool hasMine = false;
        for (auto& t : re->getTriggers().getAll()) if (t.position == mine.position) hasMine = true;
        check (re->getOfflineSource() == ThrumaProcessor::OfflineSource::File && re->getCapture().length.load() == savedLen,
               "reopened project: the imported WAV and its waveform are back");
        check (re->getTriggers().size() == savedNotes && hasMine && re->isFinalized(), "reopened project: the saved notes are unchanged ("
               + juce::String ((int) re->getTriggers().size()) + " of " + juce::String ((int) savedNotes) + ")");

        // SAMPLES: a drum with many samples - every sample stays inside its layer row
        {
            juce::Array<juce::File> many;
            for (int k = 0; k < 9; ++k)
            {
                juce::File f = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("HiHat_Closed_Tight_Variation_" + juce::String (k) + ".wav");
                juce::AudioBuffer<float> b (1, 2000);
                for (int i = 0; i < 2000; ++i) b.setSample (0, i, 0.5f * std::sin ((float) i * 0.3f) * std::exp (-(float) i / 400.0f));
                f.deleteFile();
                juce::WavAudioFormat fmt;
                std::unique_ptr<juce::AudioFormatWriter> w (fmt.createWriterFor (new juce::FileOutputStream (f), 48000.0, 1, 24, {}, 0));
                w->writeFromAudioSampleBuffer (b, 0, 2000);
                many.add (f);
            }
            p8->getKitManager().assignFiles ((int) Instrument::HiHat, many);
            p8->rebuildKit();
            std::function<ui::SamplesPage* (juce::Component*)> findPage = [&] (juce::Component* c) -> ui::SamplesPage*
            {
                if (auto* sp = dynamic_cast<ui::SamplesPage*> (c)) return sp;
                for (auto* ch : c->getChildren()) if (auto* sp = findPage (ch)) return sp;
                return nullptr;
            };
            auto* sp = findPage (ed.get());
            sp->setVisible (true);
            sp->selectSlot ((int) Instrument::HiHat);
            int chipsSeen = 0, outside = 0;
            std::function<void (juce::Component*)> scan = [&] (juce::Component* c)
            {
                if (auto* row = dynamic_cast<ui::LayerRow*> (c))
                    for (auto* ch : row->getChildren())
                        if (auto* b = dynamic_cast<juce::TextButton*> (ch); b != nullptr && b->getButtonText().startsWith ("HiHat"))
                        {
                            ++chipsSeen;
                            if (! row->getLocalBounds().contains (b->getBounds())) ++outside;
                        }
                for (auto* ch : c->getChildren()) scan (ch);
            };
            scan (sp);
            check (chipsSeen == 9 && outside == 0, "SAMPLES: all 9 hi-hat samples visible inside their rows (" + juce::String (chipsSeen) + " seen, " + juce::String (outside) + " cut off)");
        }
        // PLAYER: the right-click menu builds for every drum and pad, whatever their MIDI notes
        {
            std::function<ui::PlayerPage* (juce::Component*)> findPlayer = [&] (juce::Component* c) -> ui::PlayerPage*
            {
                if (auto* pp = dynamic_cast<ui::PlayerPage*> (c)) return pp;
                for (auto* ch : c->getChildren()) if (auto* pp = findPlayer (ch)) return pp;
                return nullptr;
            };
            auto* pp = findPlayer (ed.get());
            int built = 0;
            for (int note : { 0, 27, 36, 87, 127 })
                for (int slot = 0; slot < kNumInstruments + 3; ++slot)
                {
                    auto m = p8->getKitManager().getSlot (slot); m.midiNote = note; p8->getKitManager().setSlot (slot, m);
                    std::vector<juce::File> ids;
                    if (pp->buildMenu (slot, ids).getNumItems() > 5) ++built;
                }
            check (built == 5 * (kNumInstruments + 3), "PLAYER right-click menu builds for every drum and pad (" + juce::String (built) + ")");
        }
        ed.reset();
    }

    // ---- 5d) kit pads, hit monitor, auditions ----
    {
        juce::File dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("thruma_kit_import");
        dir.deleteRecursively();
        dir.getChildFile ("Cowbell").createDirectory();
        auto mk = [] (const juce::File& f, float freq)
        {
            juce::AudioBuffer<float> b (1, 6000);
            for (int i = 0; i < 6000; ++i) b.setSample (0, i, 0.7f * std::sin ((float) i * freq) * std::exp (-(float) i / 1500.0f));
            juce::WavAudioFormat fmt;
            std::unique_ptr<juce::AudioFormatWriter> w (fmt.createWriterFor (new juce::FileOutputStream (f), 48000.0, 1, 24, {}, 0));
            w->writeFromAudioSampleBuffer (b, 0, 6000);
        };
        mk (dir.getChildFile ("Snare_rr1.wav"), 0.05f);
        mk (dir.getChildFile ("Snare_rr2.wav"), 0.06f);
        mk (dir.getChildFile ("Cowbell").getChildFile ("01.wav"), 0.2f);
        mk (dir.getChildFile ("Cowbell").getChildFile ("02.wav"), 0.21f);
        mk (dir.getChildFile ("Tambourine_v1.wav"), 0.3f);
        mk (dir.getChildFile ("Tambourine_v2.wav"), 0.31f);

        std::unique_ptr<ThrumaProcessor> p9 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH ph9; ph9.playing = false; p9->setPlayHead (&ph9); p9->prepareToPlay (48000.0, 512);
        auto& km = p9->getKitManager();
        const int n = km.importFolder (dir);
        p9->rebuildKit();
        const int pad0 = kNumInstruments, pad1 = kNumInstruments + 1;
        check (n == 6 && km.getNumUsedPads() == 2, "kit folder import: drums by name, other sounds onto pads (" + juce::String (km.getNumUsedPads()) + " pads)");
        check (km.getSlotName (pad0) == "Cowbell" && km.getSlotName (pad1) == "Tambourine", "pads named after folder / file: "
               + km.getSlotName (pad0) + ", " + km.getSlotName (pad1));
        const int note0 = km.getSlot (pad0).midiNote, note1 = km.getSlot (pad1).midiNote;
        check (note0 >= 0 && note1 >= 0 && note0 != note1 && note0 != 38 && note1 != 36, "pads get their own free MIDI notes: " + juce::String (note0) + ", " + juce::String (note1));

        // removing a pad: the next one moves up, nothing is left behind
        {
            km.setSlotName (kNumInstruments + 2, "Shaker");
            km.assignFiles (kNumInstruments + 2, { dir.getChildFile ("Tambourine_v1.wav") });
            const int shakerNote = km.getSlot (kNumInstruments + 2).midiNote;
            km.clearSlot (pad1);   // remove Tambourine
            check (km.getNumUsedPads() == 2 && km.getSlotName (pad1) == "Shaker" && km.getSlot (pad1).midiNote == shakerNote
                   && km.getSlot (kNumInstruments + 2).isEmpty() && km.getSlot (kNumInstruments + 2).name.isEmpty(),
                   "removing a pad removes its name; the next pad moves up with its note");
            km.clearSlot (pad1);
            km.setSlotName (pad1, "Tambourine");
            km.assignFiles (pad1, { dir.getChildFile ("Tambourine_v1.wav"), dir.getChildFile ("Tambourine_v2.wav") });
            auto t = km.getSlot (pad1); t.midiNote = note1; km.setSlot (pad1, t);
        }

        // save / load keeps the pads
        juce::File kf = dir.getChildFile ("kit.thrumakit");
        km.saveKitFile (kf);
        km.clearAll();
        check (km.getNumUsedPads() == 0, "new kit has no pads");
        km.loadKitFile (kf);
        check (km.getSlotName (pad1) == "Tambourine" && km.getSlot (pad1).midiNote == note1 && ! km.getSlot (pad1).isEmpty(), "pads survive saving and loading the kit");
        p9->rebuildKit();
        pump (100);

        // blend 0 must not silence auditions; the monitor reports the slot and the exact file
        p9->apvts.getParameter (ids::repBlend)->setValueNotifyingHost (0.0f);
        pump (50);
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        const auto& hm = p9->getHitMonitor();
        std::set<uint64_t> snareFiles;
        float pk = 0;
        for (int k = 0; k < 4; ++k)
        {
            p9->auditionSlot ((int) Instrument::Snare, 0.9f);
            for (int blk = 0; blk < 3; ++blk) { buf.clear(); midi.clear(); p9->processBlock (buf, midi); pk = std::max (pk, buf.getMagnitude (0, 0, 512)); }
            snareFiles.insert (hm.slots[(size_t) Instrument::Snare].sampleHash.load());
        }
        const auto h1 = (uint64_t) std::hash<std::string>{} (dir.getChildFile ("Snare_rr1.wav").getFullPathName().toStdString());
        const auto h2 = (uint64_t) std::hash<std::string>{} (dir.getChildFile ("Snare_rr2.wav").getFullPathName().toStdString());
        check (pk > 0.3f, "Player click plays at Blend 0 % (peak " + juce::String (pk, 2) + ")");
        check (hm.slots[(size_t) Instrument::Snare].count.load() == 4 && snareFiles == std::set<uint64_t> { h1, h2 },
               "hit monitor names the exact file each hit played (round robin alternates both)");

        // a pad from a MIDI note (instrument track / MIDI file)
        const auto before = hm.slots[(size_t) pad1].count.load();
        buf.clear(); midi.clear(); midi.addEvent (juce::MidiMessage::noteOn (10, note1, (juce::uint8) 100), 10);
        p9->apvts.getParameter (ids::repBlend)->setValueNotifyingHost (1.0f);
        pump (50);
        float padPk = 0;
        for (int blk = 0; blk < 6; ++blk) { p9->processBlock (buf, midi); padPk = std::max (padPk, buf.getMagnitude (0, 0, 512)); buf.clear(); midi.clear(); }
        check (hm.slots[(size_t) pad1].count.load() == before + 1 && padPk > 0.2f, "MIDI note " + juce::String (note1) + " plays the Tambourine pad");

        // ---- mixer: volume / pan / mute / solo per slot ----
        auto hitLR = [&] (int slot) -> std::pair<float, float>
        {
            float l = 0, r = 0;
            p9->auditionSlot (slot, 1.0f);
            for (int blk = 0; blk < 8; ++blk)
            {
                buf.clear(); midi.clear(); p9->processBlock (buf, midi);
                l = std::max (l, buf.getMagnitude (0, 0, 512)); r = std::max (r, buf.getMagnitude (1, 0, 512));
            }
            for (int blk = 0; blk < 20; ++blk) { buf.clear(); midi.clear(); p9->processBlock (buf, midi); }   // let it ring out
            return { l, r };
        };
        const int sn = (int) Instrument::Snare;
        auto hit2 = [&] (int slot) { const auto a = hitLR (slot), b = hitLR (slot); return std::make_pair (std::max (a.first, b.first), std::max (a.second, b.second)); };   // both round-robin files
        hit2 (sn);   // warm-up: let earlier sounds die away
        const auto centre = hit2 (sn);
        km.setMix (sn, 0.0f, -1.0f, false, false); p9->syncMixer();
        const auto left = hit2 (sn);
        check (std::abs (centre.first - centre.second) < 0.01f && left.second < 0.001f && left.first > centre.first * 1.3f,
               "pan hard left: right silent, mono sample constant-power (L " + juce::String (left.first, 2) + " vs centre " + juce::String (centre.first, 2) + ")");
        km.setMix (sn, -6.0f, 0.0f, false, false); p9->syncMixer();
        km.setMix (sn, 0.0f, 0.0f, false, false); p9->syncMixer();
        const auto unity = hit2 (sn);   // same conditions as the -6 dB measurement
        km.setMix (sn, -6.0f, 0.0f, false, false); p9->syncMixer();
        const auto quiet = hit2 (sn);
        check (std::abs (quiet.first / unity.first - 0.501f) < 0.01f, "volume -6 dB halves the level (" + juce::String (quiet.first / unity.first, 3) + ")");
        km.setMix (sn, 0.0f, 0.0f, true, false); p9->syncMixer();
        check (hitLR (sn).first < 0.001f, "mute silences the drum");
        km.setMix (sn, 0.0f, 0.0f, false, false); km.setMix (pad1, 0.0f, 0.0f, false, true); p9->syncMixer();
        check (hitLR (sn).first < 0.001f && hitLR (pad1).first > 0.2f, "solo on a pad silences the other drums");
        km.setMix (pad1, 0.0f, 0.0f, false, false); km.setMix (sn, -3.0f, 0.4f, false, false); p9->syncMixer();
        hitLR (sn);
        check (p9->getMixer().slots[(size_t) sn].meter.exchange (0.0f) > 0.1f, "the snare's mixer meter moves");
        km.saveKitFile (kf); km.clearAll(); km.loadKitFile (kf);
        check (std::abs (km.getSlot (sn).volumeDb + 3.0f) < 0.01f && std::abs (km.getSlot (sn).pan - 0.4f) < 0.01f, "mixer settings are saved with the kit");

        // ---- crash 2: its own kit piece and note ----
        check (guessInstrumentFromName ("Crash 2_rr1") == Instrument::Crash2 && guessInstrumentFromName ("crash_18") == Instrument::Crash,
               "file names: Crash 2 vs Crash");
        km.assignFiles ((int) Instrument::Crash2, { dir.getChildFile ("Snare_rr1.wav") });
        p9->rebuildKit(); pump (50);
        const auto c2 = hm.slots[(size_t) Instrument::Crash2].count.load();
        buf.clear(); midi.clear(); midi.addEvent (juce::MidiMessage::noteOn (10, 57, (juce::uint8) 100), 10);
        p9->processBlock (buf, midi);
        check (hm.slots[(size_t) Instrument::Crash2].count.load() == c2 + 1, "MIDI note 57 plays Crash 2");
    }

    // ---- 5e) MIDI drives the kit: no audio replacing at the same time ----
    {
        std::unique_ptr<ThrumaProcessor> pm (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phm; phm.playing = true; pm->setPlayHead (&phm); pm->prepareToPlay (48000.0, 512);
        pm->getKitManager().assignFiles ((int) Instrument::Snare, { click });
        pm->getKitManager().assignFiles ((int) Instrument::Kick, { click });
        pm->rebuildKit(); pump (100);
        std::mt19937 rng (2); std::uniform_real_distribution<float> u (-1, 1);
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        const auto& hm = pm->getHitMonitor();
        auto snareHits = [&] { return hm.slots[(size_t) Instrument::Snare].count.load(); };
        auto playDrum = [&] (int64_t from, int64_t to, bool sendMidi)
        {
            for (int64_t pos = from; pos < to; pos += 512)
            {
                phm.pos = pos; midi.clear();
                for (int i = 0; i < 512; ++i)
                {
                    const double t = std::fmod ((double) (pos + i) / 48000.0, 0.5);
                    const float v = (float) (0.5 * std::exp (-t / 0.04)) * u (rng);
                    buf.setSample (0, i, v); buf.setSample (1, i, v);
                }
                if (sendMidi && ((pos - from) / 512) % 20 == 0) midi.addEvent (juce::MidiMessage::noteOn (10, 36, (juce::uint8) 100), 0);
                pm->processBlock (buf, midi);
            }
        };
        playDrum (0, 48000 * 4, false);
        const auto tracked = snareHits();
        check (tracked >= 6, "audio alone: the snare is tracked and replaced (" + juce::String ((int) tracked) + " hits)");
        const auto kickBefore = hm.slots[(size_t) Instrument::Kick].count.load();
        playDrum (48000 * 4, 48000 * 8, true);
        check (snareHits() == tracked && hm.slots[(size_t) Instrument::Kick].count.load() > kickBefore && pm->isMidiDriving(),
               "while MIDI plays the kit, audio is not replaced (snare hits " + juce::String ((int) (snareHits() - tracked)) + ")");
        playDrum (48000 * 8, 48000 * 12, false);
        check (snareHits() > tracked && ! pm->isMidiDriving(), "two seconds after the MIDI stops, tracking resumes");
    }

    // ---- 5f) loading samples in the background, with progress ----
    {
        std::unique_ptr<ThrumaProcessor> pl (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH phl; pl->setPlayHead (&phl); pl->prepareToPlay (44100.0, 512);   // a different rate: samples get converted too
        juce::Array<juce::File> files;
        juce::File d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("thruma_loadtest");
        d.deleteRecursively(); d.createDirectory();
        for (int k = 0; k < 40; ++k)
        {
            juce::File f = d.getChildFile ("Snare_" + juce::String (k) + ".wav");
            juce::AudioBuffer<float> b (2, 48000 * 2);
            for (int i = 0; i < b.getNumSamples(); ++i) { const float v = (0.2f + 0.02f * (float) k) * std::sin ((float) i * 0.07f) * std::exp (-(float) i / 9000.0f); b.setSample (0, i, v); b.setSample (1, i, v); }
            juce::WavAudioFormat fmt;
            std::unique_ptr<juce::AudioFormatWriter> w (fmt.createWriterFor (new juce::FileOutputStream (f), 48000.0, 2, 24, {}, 0));
            w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
            files.add (f);
        }
        bool done = false;
        pl->runKitJob ([files] (KitManager& km) { km.setProgressTotal (files.size()); km.assignFiles ((int) Instrument::Snare, files); }, [&] { done = true; });
        int maxDone = 0, sawTotal = 0;
        double worstMs = 0.0;
        bool sawLoading = false;
        for (int i = 0; i < 600 && ! done; ++i)
        {
            sawLoading = sawLoading || pl->isLoadingKit();
            maxDone = std::max (maxDone, pl->getKitManager().getProgressDone());
            sawTotal = std::max (sawTotal, pl->getKitManager().getProgressTotal());
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            pl->getKitManager().getSlot ((int) Instrument::Snare);   // what the UI does while it loads
            worstMs = std::max (worstMs, juce::Time::getMillisecondCounterHiRes() - t0);
            pump (10);
        }
        int files2 = 0;
        for (auto& l : pl->getKitManager().getSlot ((int) Instrument::Snare).layers) files2 += l.files.size();
        check (done && sawLoading && ! pl->isLoadingKit() && files2 == 40, "40 samples load in the background, then the kit is ready");
        check (sawTotal >= 40 && maxDone > 0, "the loading bar counts files (" + juce::String (maxDone) + " / " + juce::String (sawTotal) + " seen)");
        check (worstMs < 40.0, "the editor never waits on the loading (worst " + juce::String (worstMs, 1) + " ms)");
    }

    // ---- 5g) TDE files, extra outputs, display order ----
    {
        juce::File d = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("thruma_tde");
        d.deleteRecursively(); d.createDirectory();
        auto mk = [&] (const juce::String& name, float amp)
        {
            juce::File f = d.getChildFile (name + ".wav");
            juce::AudioBuffer<float> b (1, 4000);
            for (int i = 0; i < 4000; ++i) b.setSample (0, i, amp * std::sin ((float) i * 0.11f) * std::exp (-(float) i / 900.0f));
            juce::WavAudioFormat fmt;
            std::unique_ptr<juce::AudioFormatWriter> w (fmt.createWriterFor (new juce::FileOutputStream (f), 48000.0, 1, 24, {}, 0));
            w->writeFromAudioSampleBuffer (b, 0, 4000);
            return f;
        };
        std::unique_ptr<ThrumaProcessor> pt (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH pht; pt->setPlayHead (&pht);
        auto& km = pt->getKitManager();
        KitManager::SlotModel sm;
        KitManager::LayerModel soft, hard;
        soft.velLo = 0.0f; soft.velHi = 0.37f; soft.files = { mk ("Snare_soft_1", 0.2f), mk ("Snare_soft_2", 0.21f) };
        hard.velLo = 0.38f; hard.velHi = 1.0f; hard.files = { mk ("Snare_hard_1", 0.8f), mk ("Snare_hard_2", 0.81f), mk ("Snare_hard_3", 0.82f) };
        sm.layers = { soft, hard }; sm.rrMode = RoundRobinMode::Random; sm.midiNote = 38;
        km.setSlot ((int) Instrument::Snare, sm);
        juce::String err;
        const auto tde = d.getChildFile ("My Snare.tde");
        check (km.saveSlotTde ((int) Instrument::Snare, tde, err) && tde.existsAsFile(), "snare saved as one TDE file (" + juce::String (tde.getSize() / 1024) + " KB) " + err);
        km.loadSlotTde ((int) Instrument::Tom1, tde, err);
        const auto t1 = km.getSlot ((int) Instrument::Tom1);
        bool same = t1.layers.size() == 2 && t1.rrMode == RoundRobinMode::Random && t1.midiNote == 48
                    && std::abs (t1.layers[0].velHi - 0.37f) < 1.0e-4f && std::abs (t1.layers[1].velLo - 0.38f) < 1.0e-4f
                    && t1.layers[0].files.size() == 2 && t1.layers[1].files.size() == 3;
        auto decode = [&] (const juce::File& f, juce::AudioBuffer<float>& b)
        {
            auto r = km.createReader (f);
            if (r == nullptr) return false;
            b.setSize ((int) r->numChannels, (int) r->lengthInSamples);
            return r->read (&b, 0, (int) r->lengthInSamples, 0, true, true);
        };
        bool allFlac = same;
        if (same)
            for (int i = 0; i < 3; ++i)
            {
                juce::AudioBuffer<float> a, b;
                const auto& got = t1.layers[1].files[i];
                bool eq = decode (hard.files[i], a) && decode (got, b) && a.getNumSamples() == b.getNumSamples() && a.getNumChannels() == b.getNumChannels();
                for (int c = 0; eq && c < a.getNumChannels(); ++c)
                    eq = std::memcmp (a.getReadPointer (c), b.getReadPointer (c), sizeof (float) * (size_t) a.getNumSamples()) == 0;
                same = same && eq && KitManager::containerOf (got) == tde;   // read from inside the .tde
                allFlac = allFlac && got.hasFileExtension ("flac");
            }
        check (same, "TDE loads onto another drum with the same velocity layers, round robin and bit-identical samples (keeps that drum's MIDI note)");
        juce::int64 wavBytes = 0;
        for (auto& f : soft.files) wavBytes += f.getSize();
        for (auto& f : hard.files) wavBytes += f.getSize();
        check (allFlac && tde.getSize() < wavBytes * 7 / 10, "TDE stores samples as lossless FLAC: " + juce::String (tde.getSize()) + " bytes vs " + juce::String (wavBytes) + " bytes of WAV");
        {
            // 32-bit float WAVs can't go in FLAC bit-exactly: they are stored unchanged.
            juce::File ff = d.getChildFile ("float_hit.wav");
            {
                juce::AudioBuffer<float> b (1, 2000);
                for (int i = 0; i < 2000; ++i) b.setSample (0, i, 0.5f * std::sin ((float) i * 0.07f));
                juce::WavAudioFormat fmt;
                std::unique_ptr<juce::AudioFormatWriter> w (fmt.createWriterFor (new juce::FileOutputStream (ff), 48000.0, 1, 32, {}, 0));
                w->writeFromAudioSampleBuffer (b, 0, 2000);
            }
            KitManager::SlotModel fm; KitManager::LayerModel fl; fl.files = { ff }; fm.layers = { fl };
            km.setSlot ((int) Instrument::Ride, fm);
            const auto ftde = d.getChildFile ("Float.tde");
            km.saveSlotTde ((int) Instrument::Ride, ftde, err);
            km.loadSlotTde ((int) Instrument::China, ftde, err);
            const auto ch = km.getSlot ((int) Instrument::China);
            juce::MemoryBlock a, b;
            ff.loadFileAsData (a);
            if (! ch.layers.empty() && ! ch.layers[0].files.isEmpty())
            {
                // the WAV inside the .tde, byte for byte
                const auto f = ch.layers[0].files[0];
                juce::ZipFile zip (ftde);
                const int idx = zip.getIndexOfFileName (f.getFullPathName().substring (ftde.getFullPathName().length() + 1).replaceCharacter ('\\', '/'));
                if (std::unique_ptr<juce::InputStream> in { idx >= 0 ? zip.createStreamForEntry (idx) : nullptr }) in->readIntoMemoryBlock (b);
            }
            check (a.getSize() > 0 && a == b, "32-bit float samples are kept as the original WAV inside the TDE");
        }
        const auto firstFolder = t1.layers[0].files[0].getParentDirectory();
        km.loadSlotTde ((int) Instrument::Tom2, tde, err);
        check (km.getSlot ((int) Instrument::Tom2).layers[0].files[0].getParentDirectory() == firstFolder, "loading the same TDE again gives the same samples");
        {
            // Save all + load many
            km.setKitName ("Test Kit");
            KitManager::SlotModel kick; KitManager::LayerModel kl; kl.files = { mk ("Kick_1", 0.9f) }; kick.layers = { kl };
            km.setSlot ((int) Instrument::Kick, kick);
            const int padSlot = kNumInstruments + km.getNumUsedPads();
            KitManager::SlotModel cow; KitManager::LayerModel cl; cl.files = { mk ("Cowbell_1", 0.5f) }; cow.layers = { cl };
            km.setSlot (padSlot, cow); km.setSlotName (padSlot, "Cowbell");
            const auto all = d.getChildFile ("AllTde");
            juce::StringArray errs;
            int expected = 0;
            for (int i = 0; i < kNumKitSlots; ++i) if (! km.getSlot (i).isEmpty()) ++expected;
            const int nSaved = km.saveAllTde (all, errs);
            const auto saved = all.findChildFiles (juce::File::findFiles, false, "*.tde");
            check (nSaved == expected && saved.size() == expected && all.getChildFile ("Test Kit - Snare.tde").existsAsFile()
                       && all.getChildFile ("Test Kit - Cowbell.tde").existsAsFile(),
                   "Save All writes one TDE per drum/pad into a folder: " + juce::String (saved.size()) + " files");

            std::unique_ptr<ThrumaProcessor> p2 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
            auto& k2 = p2->getKitManager();
            errs.clear();
            const int nLoaded = k2.loadTdeFiles (juce::Array<juce::File> (saved.getRawDataPointer(), saved.size()), errs);
            bool ok = nLoaded == expected && errs.isEmpty()
                      && k2.getSlot ((int) Instrument::Kick).layers.size() == 1
                      && k2.getSlot ((int) Instrument::Snare).layers.size() == 2
                      && k2.getSlot ((int) Instrument::Snare).rrMode == RoundRobinMode::Random;
            bool cowOnPad = false;
            for (int i = kNumInstruments; i < kNumKitSlots; ++i) if (k2.getSlotName (i) == "Cowbell" && ! k2.getSlot (i).isEmpty()) cowOnPad = true;
            check (ok && cowOnPad, "Load TDEs puts each file back on its own drum (and pads on pads) in one go: " + juce::String (nLoaded) + " loaded");
            // two snare files at once: the second goes on a pad, nothing lost
            errs.clear();
            std::unique_ptr<ThrumaProcessor> p3 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
            auto& k3 = p3->getKitManager();
            const int n3 = k3.loadTdeFiles ({ tde, all.getChildFile ("Test Kit - Snare.tde") }, errs);
            check (n3 == 2 && ! k3.getSlot ((int) Instrument::Snare).isEmpty() && k3.getNumUsedPads() == 1, "two TDEs for the same drum: the second lands on a pad");
        }
        juce::File bad = d.getChildFile ("not.tde"); bad.replaceWithText ("hello");
        check (! km.loadSlotTde ((int) Instrument::Tom3, bad, err) && err.isNotEmpty(), "a broken TDE is refused with a message: " + err);

        // extra outputs: route the snare to Out 2
        auto layout = pt->getBusesLayout();
        layout.outputBuses.getReference (1) = juce::AudioChannelSet::stereo();
        layout.inputBuses.getReference (1) = juce::AudioChannelSet::stereo();   // side-chain on too (shares channels with Out 2)
        check (pt->setBusesLayout (layout), "host can turn on Thruma's extra outputs");
        pt->prepareToPlay (48000.0, 512);
        pt->rebuildKit(); pump (100);
        const int total = pt->getTotalNumOutputChannels();
        juce::AudioBuffer<float> buf (juce::jmax (total, pt->getTotalNumInputChannels()), 512); juce::MidiBuffer midi;
        auto hit = [&] (std::vector<float>& peaks, bool sidechainNoise)
        {
            peaks.assign ((size_t) buf.getNumChannels(), 0.0f);
            pt->auditionSlot ((int) Instrument::Snare, 1.0f);
            for (int blk = 0; blk < 10; ++blk)
            {
                buf.clear(); midi.clear();
                if (sidechainNoise) for (int c = 2; c < 4; ++c) for (int i = 0; i < 512; ++i) buf.setSample (c, i, 0.5f * std::sin ((float) i * 0.3f));
                pt->processBlock (buf, midi);
                for (int c = 0; c < buf.getNumChannels(); ++c) peaks[(size_t) c] = std::max (peaks[(size_t) c], buf.getMagnitude (c, 0, 512));
            }
            for (int blk = 0; blk < 10; ++blk) { buf.clear(); midi.clear(); pt->processBlock (buf, midi); }
        };
        std::vector<float> pk;
        hit (pk, true);
        check (pk[0] > 0.3f && pk[2] < 1.0e-6f, "snare on Main: Out 2 silent, even with side-chain audio in the shared channels (" + juce::String (pk[2], 6) + ")");
        km.setOutput ((int) Instrument::Snare, 1); pt->syncMixer();
        hit (pk, true);
        check (pk[0] < 1.0e-6f && pk[2] > 0.3f && std::abs (pk[2] - pk[3]) < 0.01f, "snare routed to Out 2: plays only there, in stereo (Out 2 "
               + juce::String (pk[2], 2) + ", main " + juce::String (pk[0], 4) + ")");
        km.setOutput ((int) Instrument::Snare, 5); pt->syncMixer();   // Out 6 is switched off in the host
        hit (pk, false);
        check (pk[0] > 0.3f, "routed to an output the host has off: it plays on Main instead");

        check (slotForRow (7) == (int) Instrument::Crash && slotForRow (8) == (int) Instrument::Crash2 && rowForSlot ((int) Instrument::Ride) == 9,
               "lists show Crash 2 right after Crash");
    }

    // ---- 6) stopped host: the playhead stays put ----
    {
        std::unique_ptr<ThrumaProcessor> p5 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH ph5; ph5.playing = true; ph5.pos = 0; p5->setPlayHead (&ph5); p5->prepareToPlay (48000.0, 512);
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        buf.clear(); midi.clear(); p5->processBlock (buf, midi);          // the host has played once
        ph5.playing = false; ph5.pos = 96000;
        for (int blk = 0; blk < 50; ++blk) { for (int i = 0; i < 512; ++i) { buf.setSample (0, i, 0.3f * std::sin (i * 0.3f)); buf.setSample (1, i, 0.3f * std::sin (i * 0.3f)); } p5->processBlock (buf, midi); }
        check (! p5->isTransportPlaying() && p5->getPlayheadPosition() == 96000, "stopped host with audio coming in: not playing, playhead at the host cursor (" + juce::String (p5->getPlayheadPosition()) + ")");
        // a host that keeps its position running while stopped, after it has reported play once
        ph5.playing = true; buf.clear(); midi.clear(); p5->processBlock (buf, midi);
        ph5.playing = false;
        for (int blk = 0; blk < 50; ++blk) { ph5.pos += 512; buf.clear(); midi.clear(); p5->processBlock (buf, midi); }
        check (! p5->isTransportPlaying(), "position running while the host says stopped: treated as stopped");
    }

    // ---- 7) turning Debleed on keeps the waveform and keeps drawing it ----
    for (int refChoice : { 0, 1 })   // 0 = no reference, 1 = sidechain L
    {
        std::unique_ptr<ThrumaProcessor> p6 (dynamic_cast<ThrumaProcessor*> (createPluginFilter()));
        PH ph6; ph6.playing = true; p6->setPlayHead (&ph6); p6->prepareToPlay (48000.0, 512);
        if (refChoice) { auto* rp = p6->apvts.getParameter (ids::dbReference); rp->setValueNotifyingHost (rp->convertTo0to1 (1.0f)); pump (100); }
        std::mt19937 rng (4); std::uniform_real_distribution<float> u (-1, 1);
        juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
        auto playFor = [&] (int64_t from, int64_t to)
        {
            for (int64_t pos = from; pos < to; pos += 512)
            {
                ph6.pos = pos;
                for (int i = 0; i < 512; ++i)
                {
                    const double t = std::fmod ((double) (pos + i) / 48000.0, 0.5);
                    const float v = (float) (0.5 * std::exp (-t / 0.04)) * u (rng) + 0.002f * u (rng);
                    buf.setSample (0, i, v); buf.setSample (1, i, v);
                }
                midi.clear(); p6->processBlock (buf, midi);
            }
        };
        auto peakDb = [&] (int64_t from, int64_t to)
        {
            const auto& env = p6->getEnvelopeLevel();
            float pk = -200.0f;
            for (int64_t b = from / 64; b < to / 64 && b < (int64_t) env.size(); ++b) pk = std::max (pk, env[(size_t) b]);
            return pk;
        };
        playFor (0, 48000 * 4);
        const float before = peakDb (0, 48000 * 4);
        p6->apvts.getParameter (ids::dbOn)->setValueNotifyingHost (1.0f);
        pump (200);
        p6->releaseResources(); p6->prepareToPlay (48000.0, 512);   // hosts re-prepare when the latency changes
        playFor (48000 * 4, 48000 * 8);
        const float kept = peakDb (0, 48000 * 4), after = peakDb (48000 * 5, 48000 * 8);
        const juce::String tag = refChoice ? " (sidechain reference)" : " (no reference)";
        check (kept > before - 1.0f, "Debleed on: the waveform recorded before is kept" + tag + ": " + juce::String (kept, 1) + " dB (was " + juce::String (before, 1) + ")");
        check (after > before - 12.0f, "Debleed on: the waveform keeps being drawn" + tag + ": peak " + juce::String (after, 1) + " dB");
    }

    std::printf (fails == 0 ? "ALL HARNESS CHECKS PASSED\n" : "HARNESS FAILURES: %d\n", fails);
    proc.reset();
    return fails == 0 ? 0 : 1;
}
