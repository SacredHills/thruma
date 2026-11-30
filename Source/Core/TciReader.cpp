// Thruma - drum replacement & debleed
#include "TciReader.h"

#include <algorithm>
#include <cstring>

namespace thruma
{

namespace
{
    const char kMagic[] = "TRIGGER COMPRESSED INSTRUMENT";
    constexpr size_t kHeaderSize = 0x40;

    uint32_t rd32 (const uint8_t* p) noexcept
    {
        return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
    }

    struct BitReader
    {
        const uint8_t* d; size_t bytes; uint64_t pos = 0;
        bool read (int n, uint32_t& v)
        {
            if (n == 0) { v = 0; return true; }
            if (pos + (uint64_t) n > (uint64_t) bytes * 8) return false;
            v = 0;
            for (int i = 0; i < n; ++i, ++pos)
                v = (v << 1) | ((d[pos >> 3] >> (7 - (pos & 7))) & 1u);
            return true;
        }
    };

    struct BitWriter
    {
        std::vector<uint8_t> out; uint64_t pos = 0;
        void write (int n, uint32_t v)
        {
            for (int i = n - 1; i >= 0; --i, ++pos)
            {
                if ((pos >> 3) >= out.size()) out.push_back (0);
                if ((v >> i) & 1u) out[pos >> 3] |= (uint8_t) (0x80u >> (pos & 7));
            }
        }
    };
}

bool isTciData (const uint8_t* data, size_t size) noexcept
{
    return size >= kHeaderSize && std::memcmp (data, kMagic, sizeof (kMagic) - 1) == 0;
}

int peekTciSampleCount (const uint8_t* data, size_t size) noexcept
{
    if (! isTciData (data, size)) return -1;
    for (size_t p = kHeaderSize; p + 12 <= size && p < kHeaderSize + 512;)
    {
        const uint32_t tag = rd32 (data + p), n = rd32 (data + p + 4);
        if (tag == 4 && n != 0) return (int) rd32 (data + p + 8);
        if (tag == 5) break;
        p += 8 + (n == 0 ? 0 : (tag == 8 ? n : 4));
    }
    return -1;
}

bool decodeTciSample (const uint8_t* data, size_t size, TciSample& out)
{
    if (size < 9) return false;
    const int ch = data[0];
    const uint32_t nbits = rd32 (data + 1), count = rd32 (data + 5);
    if (ch < 1 || ch > 8 || count == 0 || count % (uint32_t) ch != 0) return false;
    if ((uint64_t) nbits > (uint64_t) (size - 9) * 8) return false;

    const size_t frames = count / (size_t) ch;
    out.channels = ch;
    out.data.assign ((size_t) ch, std::vector<int32_t> (frames, 0));

    BitReader br { data + 9, size - 9 };
    size_t i = 0;
    const size_t stored = count - 1;   // the stream holds one value less; the last stays 0
    while (i < stored)
    {
        uint32_t w;
        if (! br.read (8, w) || w > 32) return false;
        const size_t n = std::min<size_t> (201, stored - i);
        for (size_t k = 0; k < n; ++k, ++i)
        {
            uint32_t v;
            if (! br.read ((int) w, v)) return false;
            int32_t x = 0;
            if (w > 0)
            {
                const uint32_t mag = w >= 2 ? (v & ((w == 32 ? 0x7fffffffu : ((1u << (w - 1)) - 1u)))) : 0u;
                x = ((v >> (w - 1)) & 1u) ? -(int32_t) mag : (int32_t) mag;
            }
            out.data[i % (size_t) ch][i / (size_t) ch] = x;
        }
    }
    return true;
}

std::vector<uint8_t> encodeTciSample (const TciSample& s, int blockValues)
{
    const size_t frames = (size_t) s.frames(), ch = (size_t) s.channels, count = frames * ch;
    std::vector<int32_t> v (count);
    for (size_t i = 0; i < count; ++i) v[i] = s.data[i % ch][i / ch];
    BitWriter bw;
    const size_t stored = count == 0 ? 0 : count - 1;
    for (size_t i = 0; i < stored; i += (size_t) blockValues)
    {
        const size_t n = std::min<size_t> ((size_t) blockValues, stored - i);
        uint32_t maxMag = 0;
        for (size_t k = 0; k < n; ++k) maxMag = std::max (maxMag, (uint32_t) std::abs ((int64_t) v[i + k]));
        int w = 1;
        while (w < 32 && (maxMag >> (w - 1)) != 0) ++w;
        bw.write (8, (uint32_t) w);
        for (size_t k = 0; k < n; ++k)
        {
            const int32_t x = v[i + k];
            bw.write (w, (x < 0 ? (1u << (w - 1)) : 0u) | (uint32_t) std::abs ((int64_t) x));
        }
    }
    std::vector<uint8_t> out (9);
    out[0] = (uint8_t) ch;
    const uint32_t nbits = (uint32_t) bw.pos, cnt = (uint32_t) count;
    for (int b = 0; b < 4; ++b) { out[1 + b] = (uint8_t) (nbits >> (8 * b)); out[5 + b] = (uint8_t) (cnt >> (8 * b)); }
    out.insert (out.end(), bw.out.begin(), bw.out.end());
    return out;
}

bool readTci (const uint8_t* data, size_t size, TciInstrument& out, std::string& error, bool decodeSamples)
{
    out = {};
    if (! isTciData (data, size)) { error = "not a Trigger instrument (.tci) file"; return false; }

    size_t p = kHeaderSize;
    TciArticulation* art = nullptr;
    TciLayer* layer = nullptr;
    while (p + 8 <= size)
    {
        const uint32_t tag = rd32 (data + p), n = rd32 (data + p + 4);
        p += 8;
        if (n == 0)   // section markers
        {
            if (tag == 7) { out.articulations.emplace_back(); art = &out.articulations.back(); layer = nullptr; }
            else if (tag == 0x0b && art != nullptr) { art->layers.emplace_back(); layer = &art->layers.back(); }
            else if (tag == 0x12) layer = nullptr;
            continue;
        }
        if (tag == 5 || tag == 8)
        {
            if (p + n > size) { error = "the file is cut short"; return false; }
            if (tag == 5)
            {
                out.sampleBlobs.emplace_back (p, (size_t) n);
                if (decodeSamples)
                {
                    TciSample s;
                    if (! decodeTciSample (data + p, n, s))
                    {
                        error = "could not decode sample " + std::to_string (out.sampleBlobs.size());
                        return false;
                    }
                    out.samples.push_back (std::move (s));
                }
                else if (n < 9 || data[p] < 1 || data[p] > 8)
                {
                    error = "sample " + std::to_string (out.sampleBlobs.size()) + " is damaged";
                    return false;
                }
            }
            else if (art != nullptr)
                art->name.assign ((const char*) data + p, n);
            p += n;
            continue;
        }
        if (p + 4 > size) break;
        const uint32_t v = rd32 (data + p);
        p += 4;
        switch (tag)
        {
            case 1:    out.version = (int) v; break;
            case 0x14: if (v >= 8000 && v <= 384000) out.sampleRate = (double) v; break;
            case 0x0c: if (layer != nullptr) layer->velLo = std::clamp ((int) v, 0, 127); break;
            case 0x0f: if (layer != nullptr && (int) v >= 0) layer->samples.push_back ((int) v); break;
            default:   break;   // Trigger's own per-layer settings (levels, dynamics): not needed
        }
    }

    if (out.sampleBlobs.empty()) { error = "it has no samples"; return false; }
    // drop references to samples that aren't there, and empty layers / articulations
    for (auto& a : out.articulations)
    {
        for (auto& l : a.layers)
            l.samples.erase (std::remove_if (l.samples.begin(), l.samples.end(),
                                             [&] (int i) { return i >= out.numSamples(); }), l.samples.end());
        a.layers.erase (std::remove_if (a.layers.begin(), a.layers.end(), [] (const TciLayer& l) { return l.samples.empty(); }),
                        a.layers.end());
    }
    out.articulations.erase (std::remove_if (out.articulations.begin(), out.articulations.end(),
                                             [] (const TciArticulation& a) { return a.layers.empty(); }), out.articulations.end());
    if (out.articulations.empty())
    {
        // no layer list: one layer with every sample as a round robin
        TciArticulation a;
        a.layers.emplace_back();
        for (int i = 0; i < out.numSamples(); ++i) a.layers.back().samples.push_back (i);
        out.articulations.push_back (std::move (a));
    }
    for (auto& a : out.articulations)
        std::stable_sort (a.layers.begin(), a.layers.end(), [] (const TciLayer& x, const TciLayer& y) { return x.velLo < y.velLo; });
    return true;
}

} // namespace thruma
