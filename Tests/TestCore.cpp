#include "TestFramework.h"
#include "TestSignals.h"

#include "Debleed.h"
#include "FFT.h"
#include "LinkHub.h"
#include "Rcu.h"
#include "Resampler.h"
#include "Triggers.h"

#include <complex>
#include <cstring>

using namespace thruma;

TEST_CASE ("FFT: matches naive DFT and round-trips")
{
    for (int n : { 16, 64, 1024, 4096 })
    {
        RealFFT fft;
        fft.prepare (n);
        sig::Rng r (n);
        std::vector<float> x ((size_t) n), y ((size_t) n);
        for (auto& v : x) v = r.uni();
        std::vector<std::complex<float>> X ((size_t) n / 2 + 1);
        fft.forward (x.data(), X.data());

        if (n <= 64)
        {
            double maxErr = 0.0;
            for (int k = 0; k <= n / 2; ++k)
            {
                std::complex<double> acc;
                for (int i = 0; i < n; ++i)
                    acc += (double) x[(size_t) i] * std::exp (std::complex<double> (0.0, -2.0 * kPi * k * i / n));
                maxErr = std::max (maxErr, std::abs (acc - std::complex<double> (X[(size_t) k])));
            }
            CHECK (maxErr < 1e-4);
        }

        fft.inverse (X.data(), y.data());
        double err = 0.0;
        for (int i = 0; i < n; ++i) err = std::max (err, (double) std::abs (x[(size_t) i] - y[(size_t) i]));
        CHECK (err < 1e-5);
    }
}

TEST_CASE ("Resampler: 44.1k -> 48k and 96k -> 44.1k preserve a sine with > 80 dB SNR")
{
    for (auto rates : { std::pair<double, double> { 44100.0, 48000.0 }, { 96000.0, 44100.0 }, { 48000.0, 96000.0 } })
    {
        const double inR = rates.first, outR = rates.second, f = 1000.0;
        std::vector<float> in ((size_t) (inR * 0.5));
        for (size_t i = 0; i < in.size(); ++i) in[i] = (float) (0.5 * std::sin (2.0 * kPi * f * i / inR));
        const auto out = resampleHighQuality (in, inR, outR);
        CHECK_NEAR ((double) out.size(), in.size() * outR / inR, 2.0);

        double sig = 0, err = 0;
        for (size_t i = 2000; i + 2000 < out.size(); ++i)
        {
            const double ref = 0.5 * std::sin (2.0 * kPi * f * i / outR);
            sig += ref * ref;
            err += (out[i] - ref) * (out[i] - ref);
        }
        const double snr = 10.0 * std::log10 (sig / (err + 1e-30));
        tf::metric ("resampler SNR (dB)", snr, "dB");
        CHECK (snr > 80.0);
    }
}

TEST_CASE ("Instruments: names map to instruments")
{
    CHECK (guessInstrumentFromName ("Kick_In_03.wav") == Instrument::Kick);
    CHECK (guessInstrumentFromName ("SNARE top v4.wav") == Instrument::Snare);
    CHECK (guessInstrumentFromName ("FloorTom_1.wav") == Instrument::Tom4);
    CHECK (guessInstrumentFromName ("china_18.wav") == Instrument::China);
    CHECK (guessInstrumentFromName ("Ride Bell.wav") == Instrument::Ride);
    CHECK (guessInstrumentFromName ("HiHat closed.wav") == Instrument::HiHat);
    CHECK (guessInstrumentFromName ("perc_01.wav") == Instrument::Count);
}

TEST_CASE ("Triggers: edit operations, serialisation round-trip")
{
    TriggerList list;
    const auto a = list.add (1000, 0.5f);
    const auto b = list.add (500, 0.9f, true);
    const auto c = list.add (2000, 0.2f);
    CHECK (list.getAll()[0].id == b);
    CHECK (list.move (a, 3000));
    CHECK (list.getAll().back().id == a);
    CHECK (list.setVelocity (c, 0.75f));
    CHECK (list.remove (b));
    CHECK (list.size() == 2);
    CHECK (list.findNearest (2010, 20) != nullptr && list.findNearest (2010, 20)->id == c);
    CHECK (list.findNearest (2500, 20) == nullptr);

    const auto bytes = list.serialise();
    TriggerList restored;
    CHECK (restored.deserialise (bytes.data(), bytes.size()));
    CHECK (restored.getAll() == list.getAll());
    // ids continue after restore
    const auto d = restored.add (10, 1.0f);
    CHECK (d > std::max (a, c));
    CHECK (! restored.deserialise (bytes.data(), 5));
}

TEST_CASE ("MIDI: file structure, tick mapping and velocities")
{
    std::vector<MidiNoteEvent> notes { { 48000, 38, 100 }, { 0, 36, 127 }, { 24000, 42, 1 } };
    const auto bytes = writeMidiFile (notes, 48000.0, 120.0, 960);
    CHECK (bytes.size() > 22);
    CHECK (std::memcmp (bytes.data(), "MThd", 4) == 0);
    CHECK (std::memcmp (bytes.data() + 14, "MTrk", 4) == 0);
    const uint32_t trackLen = (uint32_t) bytes[18] << 24 | (uint32_t) bytes[19] << 16 | (uint32_t) bytes[20] << 8 | bytes[21];
    CHECK (trackLen == bytes.size() - 22);

    // walk the track and collect note-ons with absolute ticks
    size_t p = 22;
    int64_t tick = 0;
    std::vector<std::pair<int64_t, int>> ons;
    std::vector<int> vels;
    while (p < bytes.size())
    {
        uint32_t dt = 0;
        uint8_t b;
        do { b = bytes[p++]; dt = (dt << 7) | (b & 0x7F); } while (b & 0x80);
        tick += dt;
        const uint8_t st = bytes[p++];
        if (st == 0xFF) { const uint8_t len = bytes[p + 1]; p += 2 + len; continue; }
        const uint8_t d1 = bytes[p++], d2 = bytes[p++];
        if ((st & 0xF0) == 0x90 && d2 > 0) { ons.push_back ({ tick, d1 }); vels.push_back (d2); }
    }
    CHECK (ons.size() == 3);
    if (ons.size() == 3)
    {
        CHECK (ons[0].first == 0 && ons[0].second == 36);
        CHECK (ons[1].first == 960 && ons[1].second == 42);    // 0.5 s @120 BPM = 1 beat
        CHECK (ons[2].first == 1920 && ons[2].second == 38);
        CHECK (vels[0] == 127 && vels[1] == 1 && vels[2] == 100);
    }
    CHECK (velocityToMidi (0.0f) == 1 && velocityToMidi (1.0f) == 127 && velocityToMidi (0.5f) == 64);
}

TEST_CASE ("LinkHub: timeline-aligned sharing and discontinuity handling")
{
    auto& hub = LinkHub::getInstance();
    const int id = hub.registerSource ("test-snare");
    CHECK (id >= 0);
    CHECK (hub.findSource ("test-snare") == id);

    std::vector<float> block (256), out (256);
    for (int b = 0; b < 8; ++b)
    {
        for (int i = 0; i < 256; ++i) block[(size_t) i] = (float) (b * 256 + i);
        hub.write (id, 10000 + b * 256, block.data(), 256);
    }
    CHECK (hub.read (id, 10000 + 300, out.data(), 256));
    CHECK (out[0] == 300.0f && out[255] == 555.0f);
    // future data is not available -> zeros and 'false'
    CHECK (! hub.read (id, 10000 + 8 * 256 - 100, out.data(), 256));
    CHECK (out[99] == (float) (8 * 256 - 1) && out[100] == 0.0f);
    // timeline jump: old segment no longer readable
    hub.write (id, 500000, block.data(), 256);
    CHECK (! hub.read (id, 10000, out.data(), 64));
    CHECK (hub.read (id, 500000, out.data(), 256));
    hub.unregisterSource (id);
    CHECK (hub.findSource ("test-snare") == -1);
}

TEST_CASE ("RCU: objects are freed only after the audio side moves on")
{
    struct Obj { int v; };
    RcuPublisher<Obj> pub;
    pub.publish (std::make_unique<Obj> (Obj { 1 }));
    auto* h1 = pub.acquire();
    pub.reportOldestInUse (h1->seq);
    pub.publish (std::make_unique<Obj> (Obj { 2 }));
    pub.publish (std::make_unique<Obj> (Obj { 3 }));
    CHECK (pub.getNumRetained() == 3);          // audio still holds #1
    auto* h3 = pub.acquire();
    CHECK (h3->object->v == 3);
    pub.reportOldestInUse (h3->seq);
    pub.collectGarbage();
    CHECK (pub.getNumRetained() == 1);
}

TEST_CASE ("Debleed model: remapping between sample rates keeps values per frequency")
{
    DebleedModel m;
    m.sampleRate = 48000.0;
    m.fftSize = 1024;
    const int bins = m.getNumBins();
    for (int k = 0; k < bins; ++k)
    {
        m.transfer.push_back ((float) k / bins);
        m.bleedFloor.push_back (1.0f);
        m.decayTau.push_back (0.1f + (float) k / bins);
    }
    const auto r = m.remapped (96000.0, 2048);
    CHECK (r.getNumBins() == 1025 && (int) r.transfer.size() == 1025);
    // 1 kHz -> bin ~21.3 @48k/1024 and ~21.3 @96k/2048
    const int k48 = (int) (1000.0 * 1024 / 48000.0), k96 = (int) (1000.0 * 2048 / 96000.0);
    CHECK_NEAR (r.decayTau[(size_t) k96], m.decayTau[(size_t) k48], 0.01);
    CHECK_NEAR (r.bleedFloor[10], 2.0, 1e-3);   // noise power per bin scales with N
}

#include "TciReader.h"

TEST_CASE ("TCI: Trigger instruments decode exactly (samples, velocity layers, round robins)")
{
    // build a small TCI the way Trigger lays it out: 3 samples, 2 layers
    std::vector<uint8_t> f (0x40, 0);
    const char magic[] = "TRIGGER COMPRESSED INSTRUMENT";
    std::memcpy (f.data(), magic, sizeof (magic) - 1);
    auto put32 = [&f] (uint32_t v) { for (int b = 0; b < 4; ++b) f.push_back ((uint8_t) (v >> (8 * b))); };
    auto item = [&] (uint32_t tag, uint32_t n) { put32 (tag); put32 (n); };
    auto intItem = [&] (uint32_t tag, int v) { item (tag, 8); put32 ((uint32_t) v); };

    std::vector<TciSample> src;
    uint32_t rng = 1;
    auto rnd = [&rng] { rng = rng * 1664525u + 1013904223u; return (int32_t) (rng >> 8) - (1 << 23); };
    for (int s = 0; s < 3; ++s)
    {
        TciSample t;
        t.channels = s == 1 ? 1 : 2;
        const int frames = 1000 + 377 * s;   // not a multiple of the 201-value blocks
        t.data.assign ((size_t) t.channels, std::vector<int32_t> ((size_t) frames));
        for (int c = 0; c < t.channels; ++c)
            for (int i = 0; i < frames; ++i)
            {
                // a decaying hit: big values first (some past 24-bit full scale), tiny ones at the end, both signs
                const double env = std::exp (-i / 150.0) * (s == 2 ? 1.1 : 0.5);
                t.data[(size_t) c][(size_t) i] = (int32_t) (env * rnd()) + (i % 7) - 3;
            }
        t.data.back().back() = 0;   // the format doesn't store the very last value (it is 0)
        src.push_back (t);
    }

    item (0x01, 8); put32 (4);
    intItem (0x15, 0);
    item (0x02, 0);
    intItem (0x14, 48000);
    intItem (0x04, 3);
    for (auto& s : src)
    {
        const auto blob = encodeTciSample (s);
        item (0x05, (uint32_t) blob.size());
        f.insert (f.end(), blob.begin(), blob.end());
    }
    item (0x06, 0); item (0x07, 0);
    const std::string name = "Articulation Name";
    item (0x08, (uint32_t) name.size()); f.insert (f.end(), name.begin(), name.end());
    // layers written loudest first, to check they get sorted
    item (0x0b, 0); intItem (0x0c, 64); item (0x0d, 4); put32 (0x3f69d3a7); intItem (0x0f, 2); item (0x12, 0);
    item (0x0b, 0); intItem (0x0c, 0); intItem (0x0f, 0); intItem (0x0f, 1); intItem (0x0f, 7); item (0x12, 0);
    item (0x13, 0); item (0x03, 0);

    TciInstrument inst;
    std::string err;
    CHECK (isTciData (f.data(), f.size()));
    CHECK_MSG (readTci (f.data(), f.size(), inst, err), err);
    CHECK (inst.version == 4);
    CHECK (inst.sampleRate == 48000.0);
    CHECK (inst.samples.size() == 3);
    bool same = inst.samples.size() == 3;
    for (size_t s = 0; same && s < 3; ++s)
        same = inst.samples[s].channels == src[s].channels && inst.samples[s].data == src[s].data;
    CHECK_MSG (same, "decoded samples differ from the originals");
    CHECK (inst.articulations.size() == 1);
    if (inst.articulations.size() == 1)
    {
        auto& a = inst.articulations[0];
        CHECK (a.name == name);
        CHECK (a.layers.size() == 2);
        if (a.layers.size() == 2)
        {
            CHECK (a.layers[0].velLo == 0 && a.layers[1].velLo == 64);
            CHECK (a.layers[0].samples == std::vector<int> ({ 0, 1 }));   // the missing sample 7 is dropped
            CHECK (a.layers[1].samples == std::vector<int> ({ 2 }));
        }
    }

    // damaged files fail cleanly
    auto cut = f; cut.resize (0x40 + 60);
    CHECK (! readTci (cut.data(), cut.size(), inst, err));
    std::vector<uint8_t> junk (500, 7);
    CHECK (! readTci (junk.data(), junk.size(), inst, err));
}
