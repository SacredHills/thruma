#pragma once

#include "Instruments.h"
#include "TransientDetector.h"

#include <cstdint>
#include <vector>

namespace thruma
{

/** Cutting a recording of single drum hits into one sample per hit (the CREATE page). */
struct SliceSettings
{
    Instrument instrument = Instrument::Snare;
    float sensitivity     = 0.5f;    // hit detection (as on REPLACE)
    float preRollMs       = 2.0f;    // kept before each attack
    float maxLengthMs     = 3000.0f; // longest sample
    float endBelowPeakDb  = 60.0f;   // a sample ends once it has decayed this far below its peak (and stays there)
    float fadeOutMs       = 20.0f;   // fade at the end of every sample
    int   layers          = 0;       // 0 = automatic (by loudness), else this many velocity layers
    float autoToleranceDb = 1.5f;    // automatic: hits within this loudness share a layer (round robin)
};

struct Slice
{
    int64_t start = 0, end = 0;      // samples in the recording
    int64_t onset = 0;               // the detected attack
    float attackRmsDb = -150.0f;     // loudness (first 50 ms, like the SAMPLES page's auto velocity)
    float peakDb = -150.0f;
    bool cutShort = false;           // the next hit started before this one had rung out (faded early)
    bool include = true;
    int layer = -1;                  // velocity layer (0 = softest), -1 = left out
};

/** Find every hit of a recording (channels of equal length) and where each sample should start and end. */
std::vector<Slice> findSlices (const std::vector<std::vector<float>>& audio, double sampleRate, const SliceSettings& settings);

/** Sort the included slices into velocity layers by loudness (sets Slice::layer). Returns the number of layers. */
int assignLayers (std::vector<Slice>& slices, const SliceSettings& settings);

/** The audio of one slice, with the fade-out applied. */
std::vector<std::vector<float>> cutSlice (const std::vector<std::vector<float>>& audio, const Slice& s, double sampleRate,
                                          const SliceSettings& settings);

} // namespace thruma
