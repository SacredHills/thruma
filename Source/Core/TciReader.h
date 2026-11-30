// Thruma - drum replacement & debleed
// Reader for Slate Trigger instrument files (.tci, "TRIGGER COMPRESSED INSTRUMENT"),
// so a drum someone already has as a TCI can be used as a Thruma drum.
//
// Layout (little-endian), as far as Thruma needs it:
//   0x00  "TRIGGER COMPRESSED INSTRUMENT", zero-padded to 0x40
//   then a list of items: u32 tag, u32 n, value
//     n == 0          marker, no value (begin / end of a section)
//     tag 5           a sample: n bytes (below)
//     tag 8           a name: n bytes of text
//     anything else   one 4-byte value (int or float, depending on the tag)
//   tags: 1 version, 0x14 sample rate, 4 sample count, 5 sample (x count),
//         7 articulation, 8 its name, 0x0b velocity layer, 0x0c its lowest velocity (0..127),
//         0x0f one of its samples (round robins), 0x12 end of layer
//   sample: u8 channels, u32 bit count, u32 value count (interleaved), then an MSB-first bit stream
//         of blocks: 8-bit width W, then up to 201 values of W bits, sign-magnitude
//         (top bit = sign, W-1 bits magnitude). The stream holds one value less than the count; the
//         last one is 0. Values are 24-bit scale (1.0 = 2^23) and can go a little past full scale.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace thruma
{

struct TciSample
{
    int channels = 1;
    std::vector<std::vector<int32_t>> data;   // [channel][frame], 24-bit scale
    int frames() const { return data.empty() ? 0 : (int) data[0].size(); }
};

struct TciLayer
{
    int velLo = 0;               // lowest MIDI velocity (0..127) that plays this layer
    std::vector<int> samples;    // indices into TciInstrument::samples (round robins)
};

struct TciArticulation
{
    std::string name;
    std::vector<TciLayer> layers;   // in file order (softest first)
};

struct TciInstrument
{
    int version = 0;
    double sampleRate = 44100.0;
    std::vector<TciSample> samples;                       // empty when read without decoding
    std::vector<std::pair<size_t, size_t>> sampleBlobs;   // each sample's bytes in the file (offset, size)
    int numSamples() const { return (int) sampleBlobs.size(); }
    std::vector<TciArticulation> articulations;
};

/** True if the data starts like a TCI file. */
bool isTciData (const uint8_t* data, size_t size) noexcept;

/** Number of samples the file says it holds (quick, no decoding); -1 if unknown. */
int peekTciSampleCount (const uint8_t* data, size_t size) noexcept;

/** Read a .tci file. decodeSamples = false: only the layout and where each sample is (decode one later with
    decodeTciSample on its sampleBlobs bytes). On failure returns false with a short reason in error. */
bool readTci (const uint8_t* data, size_t size, TciInstrument& out, std::string& error, bool decodeSamples = true);

/** Decode one sample item (the bytes after its tag and size). Exposed for tests. */
bool decodeTciSample (const uint8_t* data, size_t size, TciSample& out);

/** Encode one sample in the same format (used by the tests to check the decoder). */
std::vector<uint8_t> encodeTciSample (const TciSample& s, int blockValues = 201);

} // namespace thruma
