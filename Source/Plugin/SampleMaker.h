#pragma once

#include "KitManager.h"
#include "SampleSlicer.h"

#include <juce_audio_formats/juce_audio_formats.h>

namespace thruma
{

/** One recording on the CREATE page: its audio, the cuts and which are kept. */
struct MakerSource
{
    juce::String name;
    double sampleRate = 48000.0;
    std::vector<std::vector<float>> audio;   // channels (1 or 2)
    std::vector<Slice> slices;
    int numLayers = 0;
    int64_t length() const { return audio.empty() ? 0 : (int64_t) audio[0].size(); }
};

namespace SampleMaker
{
    /** Read an audio file (up to 2 channels, up to 20 minutes). */
    bool load (juce::AudioFormatManager& fm, const juce::File& f, MakerSource& out, juce::String& error);

    /** Cut the source again with these settings; keeps the user's left-out hits where the cuts stay the same. */
    void slice (MakerSource& src, const SliceSettings& st);

    /** Write the kept slices as WAV files (24-bit) into folder, grouped into velocity layers (round robin
        within a layer). Returns the layers as a kit slot. */
    KitManager::SlotModel writeSamples (const MakerSource& src, const SliceSettings& st, const juce::File& folder, juce::String& error);

    /** Where the cut samples of a source are kept (Documents/Thruma/Made/<name>). */
    juce::File folderFor (const juce::String& name);
}

} // namespace thruma
