#include "SampleMaker.h"

namespace thruma
{
namespace SampleMaker
{

bool load (juce::AudioFormatManager& fm, const juce::File& f, MakerSource& out, juce::String& error)
{
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    if (r == nullptr) { error = f.getFileName() + " is not an audio file Thruma can read."; return false; }
    const auto len = (int) std::min<juce::int64> (r->lengthInSamples, (juce::int64) (r->sampleRate * 60.0 * 20.0));
    if (len <= 0) { error = f.getFileName() + " is empty."; return false; }
    const int nch = juce::jlimit (1, 2, (int) r->numChannels);
    juce::AudioBuffer<float> buf (nch, len);
    r->read (&buf, 0, len, 0, true, nch > 1);
    out = {};
    out.name = f.getFileNameWithoutExtension();
    out.sampleRate = r->sampleRate;
    for (int c = 0; c < nch; ++c) out.audio.emplace_back (buf.getReadPointer (c), buf.getReadPointer (c) + len);
    return true;
}

void slice (MakerSource& src, const SliceSettings& st)
{
    const auto old = src.slices;
    src.slices = findSlices (src.audio, src.sampleRate, st);
    // a hit the user left out stays out if it is still found at (about) the same place
    const auto near = (int64_t) (0.005 * src.sampleRate);
    for (auto& s : src.slices)
        for (auto& o : old)
            if (! o.include && std::llabs (o.onset - s.onset) <= near) s.include = false;
    src.numLayers = assignLayers (src.slices, st);
}

juce::File folderFor (const juce::String& name)
{
    return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Thruma").getChildFile ("Made")
               .getChildFile (juce::File::createLegalFileName (name.isNotEmpty() ? name : juce::String ("Samples")));
}

KitManager::SlotModel writeSamples (const MakerSource& src, const SliceSettings& st, const juce::File& folder, juce::String& error)
{
    KitManager::SlotModel m;
    if (src.numLayers <= 0) { error = "No hits to save - all were left out."; return m; }
    if (! folder.createDirectory()) { error = "Could not create " + folder.getFullPathName(); return m; }
    // files from an earlier save of this source are replaced
    for (auto& old : folder.findChildFiles (juce::File::findFiles, false, "*.wav")) old.deleteFile();

    m.layers.resize ((size_t) src.numLayers);
    std::vector<int> rr ((size_t) src.numLayers, 0);
    const auto base = juce::File::createLegalFileName (src.name.isNotEmpty() ? src.name : juce::String ("Sample"));
    juce::WavAudioFormat wav;
    for (auto& s : src.slices)
    {
        if (! s.include || s.layer < 0 || s.layer >= src.numLayers) continue;
        const auto audio = cutSlice (src.audio, s, src.sampleRate, st);
        if (audio.empty() || audio[0].empty()) continue;
        const auto f = folder.getChildFile (base + "_v" + juce::String (s.layer + 1).paddedLeft ('0', 2)
                                            + "_rr" + juce::String (++rr[(size_t) s.layer]).paddedLeft ('0', 2) + ".wav");
        juce::AudioBuffer<float> b ((int) audio.size(), (int) audio[0].size());
        for (int c = 0; c < b.getNumChannels(); ++c) b.copyFrom (c, 0, audio[(size_t) c].data(), b.getNumSamples());
        std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::FileOutputStream> (f);
        if (! static_cast<juce::FileOutputStream*> (os.get())->openedOk()) { error = "Could not write " + f.getFullPathName(); return {}; }
        auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (src.sampleRate)
                                              .withNumChannels (b.getNumChannels()).withBitsPerSample (24));
        if (w == nullptr || ! w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples())) { error = "Could not write " + f.getFullPathName(); return {}; }
        m.layers[(size_t) s.layer].files.add (f);
    }
    // velocity ranges: the layers share 1..127 evenly, softest first (like Auto velocity on the SAMPLES page)
    const int n = src.numLayers;
    for (int l = 0; l < n; ++l)
    {
        m.layers[(size_t) l].velLo = (float) l / (float) n;
        m.layers[(size_t) l].velHi = (float) (l + 1) / (float) n;
    }
    m.layers.erase (std::remove_if (m.layers.begin(), m.layers.end(), [] (const KitManager::LayerModel& l) { return l.files.isEmpty(); }), m.layers.end());
    return m;
}

} // namespace SampleMaker
} // namespace thruma
