#include "TestFramework.h"
#include "TestSignals.h"

#include "Kit.h"
#include "SampleEngine.h"

#include <map>
#include <set>

using namespace thruma;

namespace
{
    SamplePtr makeSample (const std::string& name, float peak, int len, double sr, int onset = 0, int channels = 1)
    {
        std::vector<std::vector<float>> ch ((size_t) channels, std::vector<float> ((size_t) len, 0.0f));
        for (int c = 0; c < channels; ++c)
            for (int i = onset; i < len; ++i)
                ch[(size_t) c][(size_t) i] = peak * std::exp (-(i - onset) / (0.02f * (float) sr)) * (i == onset ? 1.0f : 0.5f);
        return SampleData::create (name, name, std::move (ch), sr);
    }

    std::vector<float> render (SampleEngine& e, int n, int block = 64)
    {
        std::vector<float> out ((size_t) n, 0.0f);
        for (int s = 0; s < n; s += block)
        {
            float* p[1] = { out.data() + s };
            e.render (p, 1, std::min (block, n - s));
        }
        return out;
    }
}

TEST_CASE ("Samples: round-robin cycles through a layer in order")
{
    const double sr = 48000.0;
    Kit kit;
    auto& slot = kit.slots[(size_t) Instrument::Snare];
    VelocityLayer l;
    for (int i = 0; i < 4; ++i) l.samples.push_back (makeSample ("rr" + std::to_string (i), 0.5f, 1000, sr));
    slot.layers.push_back (l);
    slot.finalise();

    SampleEngine e;
    e.prepare (sr);
    PlaybackSettings ps;
    std::vector<std::string> picked;
    for (int i = 0; i < 9; ++i)
    {
        e.trigger (kit, 1, Instrument::Snare, 0.8f, 0, ps);
        picked.push_back (e.getLastTriggeredSample()->name);
    }
    CHECK (picked[0] == "rr0" && picked[1] == "rr1" && picked[2] == "rr2" && picked[3] == "rr3" && picked[4] == "rr0" && picked[8] == "rr0");
}

TEST_CASE ("Samples: random mode never repeats and covers the group")
{
    const double sr = 48000.0;
    Kit kit;
    auto& slot = kit.slots[(size_t) Instrument::Kick];
    slot.rrMode = RoundRobinMode::Random;
    VelocityLayer l;
    for (int i = 0; i < 5; ++i) l.samples.push_back (makeSample ("s" + std::to_string (i), 0.5f, 500, sr));
    slot.layers.push_back (l);
    slot.finalise();

    SampleEngine e;
    e.prepare (sr);
    PlaybackSettings ps;
    const SampleData* prev = nullptr;
    std::map<std::string, int> counts;
    bool repeated = false;
    for (int i = 0; i < 500; ++i)
    {
        e.trigger (kit, 1, Instrument::Kick, 0.5f, 0, ps);
        const auto* s = e.getLastTriggeredSample();
        repeated |= (s == prev);
        prev = s;
        counts[s->name]++;
        if (i % 16 == 0) render (e, 256);   // let voices run so the pool recycles
    }
    CHECK (! repeated);
    CHECK (counts.size() == 5);
    for (auto& [k, c] : counts) CHECK (c > 60);   // roughly uniform (expected 100)
}

TEST_CASE ("Samples: velocity layers and layer building by loudness")
{
    const double sr = 48000.0;
    std::vector<SamplePtr> s;
    // three loudness groups: ~-26 dB (2 samples), ~-12 dB (3 samples), ~-2 dB (1 sample)
    s.push_back (makeSample ("soft1", 0.05f, 2000, sr));
    s.push_back (makeSample ("soft2", 0.052f, 2000, sr));
    s.push_back (makeSample ("mid1", 0.25f, 2000, sr));
    s.push_back (makeSample ("mid2", 0.26f, 2000, sr));
    s.push_back (makeSample ("mid3", 0.24f, 2000, sr));
    s.push_back (makeSample ("hard", 0.8f, 2000, sr));
    auto layers = buildLayersByLoudness (s);
    CHECK (layers.size() == 3);
    if (layers.size() == 3)
    {
        CHECK (layers[0].samples.size() == 2 && layers[1].samples.size() == 3 && layers[2].samples.size() == 1);
        CHECK (layers[2].samples[0]->name == "hard");
    }

    Kit kit;
    auto& slot = kit.slots[(size_t) Instrument::Snare];
    slot.layers = layers;
    slot.finalise();
    SampleEngine e;
    e.prepare (sr);
    PlaybackSettings ps;
    e.trigger (kit, 1, Instrument::Snare, 0.1f, 0, ps);
    CHECK (e.getLastTriggeredLayer() == 0);
    e.trigger (kit, 1, Instrument::Snare, 0.5f, 0, ps);
    CHECK (e.getLastTriggeredLayer() == 1);
    e.trigger (kit, 1, Instrument::Snare, 0.95f, 0, ps);
    CHECK (e.getLastTriggeredLayer() == 2);
}

TEST_CASE ("Samples: sample-accurate start across block boundaries, polarity, gain, auto-align")
{
    const double sr = 48000.0;
    Kit kit;
    auto& slot = kit.slots[(size_t) Instrument::Kick];
    VelocityLayer l;
    l.samples.push_back (makeSample ("k", 0.5f, 4000, sr, 100));   // transient 100 samples into the file
    slot.layers.push_back (l);
    slot.finalise();

    for (int delay : { 0, 37, 63, 64, 200, 1000 })
    {
        SampleEngine e;
        e.prepare (sr);
        PlaybackSettings ps;
        ps.velocityResponse = 0.0f;
        e.trigger (kit, 1, Instrument::Kick, 1.0f, delay, ps);
        const auto out = render (e, 3000, 64);
        int first = -1;
        for (int i = 0; i < 3000; ++i) if (std::abs (out[(size_t) i]) > 0.25f) { first = i; break; }
        // auto-align skips the leading 100 samples minus 0.25 ms (12 samples) of pre-roll
        CHECK_MSG (first == delay + 12, "delay " + std::to_string (delay) + " -> " + std::to_string (first));
    }

    // polarity + gain
    SampleEngine e;
    e.prepare (sr);
    PlaybackSettings ps;
    ps.velocityResponse = 0.0f;
    ps.invertPolarity = true;
    ps.gainDb = -6.0f;
    ps.autoAlign = false;
    e.trigger (kit, 1, Instrument::Kick, 1.0f, 0, ps);
    const auto out = render (e, 400);
    CHECK_NEAR (out[100], -0.5f * dbToGain (-6.0f), 1e-4);
}

TEST_CASE ("Samples: velocity response maps dynamics, voice stealing stays click-free")
{
    const double sr = 48000.0;
    Kit kit;
    auto& slot = kit.slots[(size_t) Instrument::Snare];
    VelocityLayer l;
    l.samples.push_back (makeSample ("s", 0.5f, 48000, sr));
    slot.layers.push_back (l);
    slot.finalise();

    auto peakFor = [&] (float vel, float resp)
    {
        SampleEngine e;
        e.prepare (sr);
        PlaybackSettings ps;
        ps.velocityResponse = resp;
        ps.dynamicRangeDb = 40.0f;
        e.trigger (kit, 1, Instrument::Snare, vel, 0, ps);
        const auto o = render (e, 64);
        return gainToDb (std::abs (o[0]));
    };
    CHECK_NEAR (peakFor (0.5f, 1.0f) - peakFor (1.0f, 1.0f), -20.0, 0.1);
    CHECK_NEAR (peakFor (0.5f, 0.5f) - peakFor (1.0f, 0.5f), -10.0, 0.1);
    CHECK_NEAR (peakFor (0.1f, 0.0f) - peakFor (1.0f, 0.0f), 0.0, 0.01);

    // hammer one instrument far beyond its polyphony: output must stay finite with no big jumps
    SampleEngine e;
    e.prepare (sr);
    PlaybackSettings ps;
    std::vector<float> out;
    for (int b = 0; b < 400; ++b)
    {
        e.trigger (kit, 1, Instrument::Snare, 0.9f, 10, ps);
        std::vector<float> blk (32, 0.0f);
        float* p[1] = { blk.data() };
        e.render (p, 1, 32);
        out.insert (out.end(), blk.begin(), blk.end());
    }
    bool finite = true;
    for (auto v : out) finite &= std::isfinite (v);
    CHECK (finite);
    CHECK (e.getNumActiveVoices() <= 2 * SampleEngine::kMaxVoicesPerInstrument);   // limit + voices still fading out
}

TEST_CASE ("Samples: kit resampling to the host rate keeps transient position and level")
{
    Kit kit;
    auto& slot = kit.slots[(size_t) Instrument::Snare];
    VelocityLayer l;
    l.samples.push_back (makeSample ("s", 0.5f, 44100, 44100.0, 441));   // transient at 10 ms
    slot.layers.push_back (l);
    slot.finalise();
    const auto k96 = kit.resampledTo (96000.0);
    const auto& s96 = *k96->slots[(size_t) Instrument::Snare].layers[0].samples[0];
    CHECK_NEAR (s96.getLength(), 96000, 2);
    CHECK_NEAR (s96.onsetOffset + msToSamples (0.25, 96000.0), 960, 3);
    CHECK_NEAR (s96.peakDb, kit.slots[(size_t) Instrument::Snare].layers[0].samples[0]->peakDb, 3.0);
}

TEST_CASE ("Samples: a drum's extra mics play the same hit (layer, round robin, alignment), with their own mix and output")
{
    const double sr = 48000.0;
    Kit kit;
    auto& slot = kit.slots[(size_t) Instrument::Kick];
    // main mic ("In") and a room mic with the same layout: 2 layers x 3 round robins; the room starts later (onset 40)
    for (int l = 0; l < 2; ++l)
    {
        VelocityLayer in, room;
        in.velLo = room.velLo = l * 0.5f;
        in.velHi = room.velHi = (l + 1) * 0.5f;
        for (int r = 0; r < 3; ++r)
        {
            const auto tag = std::to_string (l) + "_" + std::to_string (r);
            in.samples.push_back (makeSample ("in" + tag, 0.3f + 0.4f * (float) l, 4000, sr, 100));
            room.samples.push_back (makeSample ("room" + tag, 0.1f + 0.1f * (float) l, 4000, sr, 140));
        }
        slot.layers.push_back (in);
        MicSet* m = slot.mics.empty() ? &slot.mics.emplace_back() : &slot.mics[0];
        m->name = "Room";
        m->layers.push_back (room);
    }
    // a second extra mic with fewer round robins (2) and one layer
    {
        MicSet oh; oh.name = "OH";
        VelocityLayer L;
        for (int r = 0; r < 2; ++r) L.samples.push_back (makeSample ("oh" + std::to_string (r), 0.05f, 4000, sr, 100));
        oh.layers.push_back (L);
        slot.mics.push_back (oh);
    }
    slot.finalise();

    SampleEngine e;
    e.prepare (sr);
    PlaybackSettings ps;
    bool same = true, ohOk = true;
    for (int i = 0; i < 12; ++i)
    {
        const float vel = (i % 4) < 2 ? 0.3f : 0.9f;
        e.trigger (kit, 1, Instrument::Kick, vel, 0, ps);
        const auto in = e.getLastTriggeredSample()->name, room = e.getLastTriggeredMicSample (0)->name;
        same = same && room == "room" + in.substr (2);
        ohOk = ohOk && e.getLastTriggeredMicSample (1) != nullptr;
    }
    CHECK_MSG (same, "the room mic plays the same layer and round robin as the main mic");
    CHECK (ohOk);
    e.reset();

    // timing: the room keeps its own delay relative to the close mic (both skip the main mic's lead-in)
    SlotMixer mixer;
    e.setMixer (&mixer);
    mixer.slots[(size_t) Instrument::Kick].mics[1].mute.store (true);   // OH off
    mixer.slots[(size_t) Instrument::Kick].mics[0].gain.store (0.0f);   // room silent first: main alone
    e.trigger (kit, 1, Instrument::Kick, 0.9f, 10, ps);
    auto mainOnly = render (e, 2000);
    e.reset();
    mixer.slots[(size_t) Instrument::Kick].mics[0].gain.store (1.0f);
    mixer.slots[(size_t) Instrument::Kick].mute.store (true);            // drum muted: every mic silent
    e.trigger (kit, 1, Instrument::Kick, 0.9f, 10, ps);
    auto muted = render (e, 2000);
    float mutedPk = 0; for (auto x : muted) mutedPk = std::max (mutedPk, std::abs (x));
    CHECK (mutedPk == 0.0f);
    e.reset();
    mixer.slots[(size_t) Instrument::Kick].mute.store (false);
    // room on its own output
    mixer.slots[(size_t) Instrument::Kick].mics[0].output.store (2);
    std::vector<float> mainOut (2000, 0.0f), auxL (2000, 0.0f), auxR (2000, 0.0f);
    AuxTargets aux;
    e.trigger (kit, 1, Instrument::Kick, 0.9f, 10, ps);
    for (int s = 0; s < 2000; s += 64)
    {
        const int n = std::min (64, 2000 - s);
        float* p[1] = { mainOut.data() + s };
        aux.ch[1][0] = auxL.data() + s; aux.ch[1][1] = auxR.data() + s; aux.numCh[1] = 2;
        e.render (p, 1, n, &aux);
    }
    auto firstAbove = [] (const std::vector<float>& v, float t) { for (size_t i = 0; i < v.size(); ++i) if (std::abs (v[i]) > t) return (int) i; return -1; };
    const int tMain = firstAbove (mainOnly, 0.05f), tMain2 = firstAbove (mainOut, 0.05f), tRoom = firstAbove (auxL, 0.02f);
    CHECK_MSG (tMain > 0 && tMain == tMain2, "main mic plays the same with the room routed away: " + std::to_string (tMain) + " / " + std::to_string (tMain2));
    CHECK_MSG (tRoom - tMain == 40, "room mic transient 40 samples after the main mic, as recorded: " + std::to_string (tRoom - tMain));
    float sameMain = 0; for (int i = 0; i < 2000; ++i) sameMain = std::max (sameMain, std::abs (mainOut[(size_t) i] - mainOnly[(size_t) i]));
    CHECK_MSG (sameMain < 1.0e-6f, "the room went to its own output, the main output has only the main mic");
    CHECK (mixer.slots[(size_t) Instrument::Kick].mics[0].meter.load() > 0.0f);
}
