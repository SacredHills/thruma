#include "SampleSlicer.h"

#include "DspUtils.h"
#include "Triggers.h"

#include <algorithm>
#include <cmath>

namespace thruma
{

namespace
{
    float peakAt (const std::vector<std::vector<float>>& a, int64_t i) noexcept
    {
        float m = 0.0f;
        for (auto& ch : a) m = std::max (m, std::abs (ch[(size_t) i]));
        return m;
    }
}

std::vector<Slice> findSlices (const std::vector<std::vector<float>>& audio, double sr, const SliceSettings& st)
{
    std::vector<Slice> out;
    if (audio.empty() || audio[0].empty()) return out;
    const auto len = (int64_t) audio[0].size();

    // detect on the mono mix, with the drum's own detection profile (isolated hits: no bleed to worry about)
    std::vector<float> mono ((size_t) len, 0.0f);
    for (auto& ch : audio)
        for (int64_t i = 0; i < len; ++i) mono[(size_t) i] += ch[(size_t) i] / (float) audio.size();
    DetectorSettings ds;
    ds.instrument = st.instrument;
    ds.sensitivity = st.sensitivity;
    const auto hits = analyseTake (mono.data(), len, sr, ds);

    const auto pre = (int64_t) msToSamples (st.preRollMs, sr);
    const auto maxLen = (int64_t) msToSamples (st.maxLengthMs, sr);
    const auto gap = (int64_t) msToSamples (1.0, sr);
    const auto win = std::max<int64_t> (1, msToSamples (10.0, sr));
    const auto attackLen = (int64_t) msToSamples (50.0, sr);

    for (size_t h = 0; h < hits.size(); ++h)
    {
        Slice s;
        s.onset = hits[h].position;
        s.start = std::max<int64_t> (0, s.onset - pre);
        const int64_t nextStart = h + 1 < hits.size() ? std::max<int64_t> (s.start + 1, hits[h + 1].position - pre - gap) : len;
        int64_t limit = std::min ({ len, s.start + maxLen, nextStart });

        // loudness and peak of the attack (first 50 ms from the attack), like the SAMPLES page measures samples
        float peak = 0.0f;
        double sumSq = 0.0;
        int64_t n = 0;
        for (int64_t i = s.onset; i < std::min (limit, s.onset + attackLen); ++i, ++n)
        {
            const float m = peakAt (audio, i);
            peak = std::max (peak, m);
            sumSq += (double) m * m;
        }
        s.peakDb = gainToDb (peak);
        s.attackRmsDb = gainToDb ((float) std::sqrt (sumSq / (double) std::max<int64_t> (1, n)));

        // the end: the last 10 ms window (before the limit) still louder than peak - endBelowPeakDb, plus one window
        const float endLevel = peak * dbToGain (-st.endBelowPeakDb);
        int64_t end = s.onset + win;
        for (int64_t w = limit - win; w > s.onset; w -= win)
        {
            float m = 0.0f;
            for (int64_t i = w; i < std::min (limit, w + win); ++i) m = std::max (m, peakAt (audio, i));
            if (m > endLevel) { end = std::min (limit, w + 2 * win); break; }
        }
        s.end = std::max (s.onset + win, end);
        // still ringing where the next hit starts (or at the length limit): it gets cut there, with the fade
        s.cutShort = limit < len && s.end >= limit - win && limit == nextStart;
        s.end = std::min (s.end, limit);
        out.push_back (s);
    }
    return out;
}

int assignLayers (std::vector<Slice>& slices, const SliceSettings& st)
{
    std::vector<Slice*> inc;
    for (auto& s : slices) { s.layer = -1; if (s.include) inc.push_back (&s); }
    if (inc.empty()) return 0;
    std::sort (inc.begin(), inc.end(), [] (const Slice* a, const Slice* b) { return a->attackRmsDb < b->attackRmsDb; });
    int layers = 0;
    if (st.layers <= 0)
    {
        // automatic: a new layer whenever the loudness has risen more than the tolerance since the layer began
        float groupStart = inc.front()->attackRmsDb;
        for (auto* s : inc)
        {
            if (layers == 0 || s->attackRmsDb - groupStart > st.autoToleranceDb) { ++layers; groupStart = s->attackRmsDb; }
            s->layer = layers - 1;
        }
    }
    else
    {
        // a fixed number of layers: equal numbers of hits per layer, softest to loudest
        layers = std::min (st.layers, (int) inc.size());
        for (size_t i = 0; i < inc.size(); ++i) inc[i]->layer = (int) (i * (size_t) layers / inc.size());
    }
    return layers;
}

std::vector<std::vector<float>> cutSlice (const std::vector<std::vector<float>>& audio, const Slice& s, double sr, const SliceSettings& st)
{
    std::vector<std::vector<float>> out;
    if (audio.empty()) return out;
    const auto from = std::clamp<int64_t> (s.start, 0, (int64_t) audio[0].size());
    const auto to = std::clamp<int64_t> (s.end, from, (int64_t) audio[0].size());
    const auto fade = std::min<int64_t> (to - from, msToSamples (st.fadeOutMs, sr));
    for (auto& ch : audio)
    {
        std::vector<float> c (ch.begin() + from, ch.begin() + to);
        for (int64_t i = 0; i < fade; ++i)
        {
            const float g = (float) i / (float) std::max<int64_t> (1, fade);   // 0 at the very end
            c[(size_t) ((int64_t) c.size() - 1 - i)] *= g * g;
        }
        out.push_back (std::move (c));
    }
    return out;
}

} // namespace thruma
