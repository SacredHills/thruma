#include <limits>
#include "Triggers.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace thruma
{

//==============================================================================
void TriggerList::sort()
{
    std::stable_sort (triggers.begin(), triggers.end(),
                      [] (const Trigger& a, const Trigger& b) { return a.position < b.position; });
}

uint32_t TriggerList::add (int64_t position, float velocity, bool ghost)
{
    Trigger t;
    t.position = std::max<int64_t> (0, position);
    t.velocity = std::clamp (velocity, 0.0f, 1.0f);
    t.ghost = ghost;
    t.id = nextId++;
    triggers.insert (triggers.begin() + (long) lowerBound (t.position), t);
    return t.id;
}

void TriggerList::addWithId (const Trigger& t)
{
    triggers.insert (triggers.begin() + (long) lowerBound (t.position), t);
    nextId = std::max (nextId, t.id + 1);
}

bool TriggerList::remove (uint32_t id)
{
    auto it = std::find_if (triggers.begin(), triggers.end(), [id] (const Trigger& t) { return t.id == id; });
    if (it == triggers.end()) return false;
    triggers.erase (it);
    return true;
}

bool TriggerList::move (uint32_t id, int64_t newPosition)
{
    auto it = std::find_if (triggers.begin(), triggers.end(), [id] (const Trigger& t) { return t.id == id; });
    if (it == triggers.end()) return false;
    it->position = std::max<int64_t> (0, newPosition);
    sort();
    return true;
}

bool TriggerList::setVelocity (uint32_t id, float velocity)
{
    for (auto& t : triggers)
        if (t.id == id) { t.velocity = std::clamp (velocity, 0.0f, 1.0f); return true; }
    return false;
}

const Trigger* TriggerList::find (uint32_t id) const noexcept
{
    for (auto& t : triggers)
        if (t.id == id) return &t;
    return nullptr;
}

const Trigger* TriggerList::findNearest (int64_t position, int64_t tolerance) const noexcept
{
    const auto i = lowerBound (position);
    const Trigger* best = nullptr;
    int64_t bestD = tolerance + 1;
    for (size_t j = (i > 0 ? i - 1 : 0); j < std::min (triggers.size(), i + 1); ++j)
    {
        const int64_t d = std::llabs (triggers[j].position - position);
        if (d < bestD) { bestD = d; best = &triggers[j]; }
    }
    return best;
}

void TriggerList::setAll (std::vector<Trigger> t)
{
    triggers = std::move (t);
    for (auto& x : triggers)
        if (x.id == 0) x.id = nextId++;
        else nextId = std::max (nextId, x.id + 1);
    sort();
}

size_t TriggerList::removeUnlockedInRange (int64_t from, int64_t to)
{
    const auto a = triggers.begin() + (long) lowerBound (from);
    const auto b = triggers.begin() + (long) lowerBound (to);
    const auto newEnd = std::remove_if (a, b, [] (const Trigger& t) { return ! t.locked; });
    const auto n = (size_t) (b - newEnd);
    triggers.erase (newEnd, b);
    return n;
}

size_t TriggerList::lowerBound (int64_t p) const noexcept
{
    return (size_t) (std::lower_bound (triggers.begin(), triggers.end(), p,
                                       [] (const Trigger& t, int64_t v) { return t.position < v; }) - triggers.begin());
}

size_t TriggerSnapshot::lowerBound (int64_t p) const noexcept
{
    return (size_t) (std::lower_bound (triggers.begin(), triggers.end(), p,
                                       [] (const Trigger& t, int64_t v) { return t.position < v; }) - triggers.begin());
}

// Binary format: "THT1" u32 count, then per trigger: i64 pos, f32 vel, u8 flags (1 = ghost, 2 = locked), u32 id.
std::vector<uint8_t> TriggerList::serialise() const
{
    std::vector<uint8_t> out;
    out.reserve (8 + triggers.size() * 17);
    auto put = [&out] (const void* p, size_t n)
    {
        auto* b = static_cast<const uint8_t*> (p);
        out.insert (out.end(), b, b + n);  // host is little-endian on all supported targets
    };
    out.insert (out.end(), { 'T', 'H', 'T', '1' });
    const auto count = (uint32_t) triggers.size();
    put (&count, 4);
    for (auto& t : triggers)
    {
        put (&t.position, 8);
        put (&t.velocity, 4);
        const uint8_t g = (uint8_t) ((t.ghost ? 1 : 0) | (t.locked ? 2 : 0));
        put (&g, 1);
        put (&t.id, 4);
    }
    return out;
}

bool TriggerList::deserialise (const uint8_t* data, size_t size)
{
    if (size < 8 || std::memcmp (data, "THT1", 4) != 0) return false;
    uint32_t count;
    std::memcpy (&count, data + 4, 4);
    if (size < 8 + (size_t) count * 17) return false;
    std::vector<Trigger> v;
    v.reserve (count);
    const uint8_t* p = data + 8;
    for (uint32_t i = 0; i < count; ++i)
    {
        Trigger t;
        std::memcpy (&t.position, p, 8); p += 8;
        std::memcpy (&t.velocity, p, 4); p += 4;
        t.ghost = (*p & 1) != 0;
        t.locked = (*p & 2) != 0;
        ++p;
        std::memcpy (&t.id, p, 4); p += 4;
        v.push_back (t);
    }
    setAll (std::move (v));
    return true;
}

//==============================================================================
DrumModel learnFromCandidates (const std::vector<CandidateInfo>& cands, float refDb, const SpectralTemplate& tmpl,
                               const std::vector<UserLabel>* labels, double sampleRate)
{
    std::vector<int> label (cands.size(), 0);   // +1 drum, -1 bleed (from the user)
    if (labels != nullptr)
    {
        const auto near = (int64_t) (0.008 * sampleRate);
        for (auto& l : *labels)
        {
            auto it = std::lower_bound (cands.begin(), cands.end(), l.position - near,
                                        [] (const CandidateInfo& c, int64_t v) { return c.position < v; });
            int best = -1;
            int64_t bestD = near + 1;
            for (; it != cands.end() && it->position <= l.position + near; ++it)
                if (std::llabs (it->position - l.position) < bestD) { bestD = std::llabs (it->position - l.position); best = (int) (it - cands.begin()); }
            if (best >= 0) label[(size_t) best] = l.isDrum ? 1 : -1;
        }
    }
    std::vector<ShapeExample> drum, bleed;
    for (size_t i = 0; i < cands.size(); ++i)
    {
        const auto& c = cands[i];
        const float rel = c.peakDb - refDb;
        if (label[i] != 0) { (label[i] > 0 ? drum : bleed).push_back ({ c.shape, rel, 4.0f, true }); continue; }
        const float d = tmpl.isValid() ? TransientDetector::shapeDistanceNoTilt (c.shape, tmpl) : 0.0f;
        if (c.accepted)
        {
            // the hits it is sure about: the loud ones, and quieter ones that clearly sound like them
            if (rel >= -6.0f) drum.push_back ({ c.shape, rel, 1.0f, false });
            else if (tmpl.isValid() && d <= 2.5f) drum.push_back ({ c.shape, rel, 0.5f, false });
        }
        else if (c.rearmed && rel >= -40.0f && tmpl.isValid() && d > 3.5f)
            bleed.push_back ({ c.shape, rel, 1.0f, false });   // clearly not this drum
    }
    return learnDrumModel (drum, bleed);
}

std::vector<Trigger> analyseTake (const float* audio, int64_t length, double sampleRate,
                                  const DetectorSettings& settings, float* outVelocityRefDb,
                                  SpectralTemplate* outTemplate, std::vector<float>* outLevel,
                                  std::vector<float>* outThreshold, int decim, std::vector<Rejection>* outRejected,
                                  const std::vector<UserLabel>* labels, DrumModel* outModel)
{
    TransientDetector det;
    det.prepare (sampleRate);
    det.setSettings (settings);
    det.setRecordCandidates (true);

    // pass 1: adaptive reference, collect peaks and every candidate's sound
    det.reset (0);
    std::vector<DetectedHit> hits;
    std::vector<CandidateInfo> cands;
    for (int64_t i = 0; i < length; ++i)
    {
        DetectedHit h;
        if (det.processSample (audio[i], h)) hits.push_back (h);
        if (CandidateInfo c; det.takeCandidate (c)) cands.push_back (c);
    }

    float ref = -12.0f;
    SpectralTemplate tmpl;
    if (! hits.empty())
    {
        std::vector<float> peaks;
        for (auto& h : hits) peaks.push_back (h.peakDb);
        std::sort (peaks.begin(), peaks.end());
        ref = peaks[std::min (peaks.size() - 1, (size_t) (peaks.size() * 0.98))];

        // fingerprint from the confident (loud) hits of the whole take
        for (auto& h : hits)
        {
            if (h.peakDb < ref - 6.0f) continue;
            for (int i = 0; i < SpectralTemplate::kBands; ++i) tmpl.shape[(size_t) i] += h.shape[(size_t) i];
            ++tmpl.count;
        }
        if (tmpl.count > 0)
            for (auto& v : tmpl.shape) v /= (float) tmpl.count;
        tmpl.learnedAtRefDb = ref;
    }

    // the take's bleed level, re-expressed against the take reference
    const float bleedAbs = std::isfinite (det.getBleedLevel()) ? det.getBleedLevel() + det.getVelocityReference() : std::numeric_limits<float>::quiet_NaN();
    const float bleedRel = std::isfinite (bleedAbs) ? std::min (-1.0f, bleedAbs - ref) : std::numeric_limits<float>::quiet_NaN();

    // learn from itself (and the user's corrections), then a self-training round: learn again from what the
    // learned model decided, and run the final pass with that
    DrumModel model = learnFromCandidates (cands, ref, tmpl, labels, sampleRate);
    std::vector<Trigger> out;
    for (int round = 0; round < 2; ++round)
    {
        const bool last = round == 1;
        det.setBleedLevel (bleedRel);
        det.setVelocityReference (ref);
        det.setSpectralTemplate (tmpl);
        det.setDrumModel (model);
        det.reset (0);
        out.clear();
        cands.clear();
        if (last && outRejected != nullptr) outRejected->clear();
        if (last && outLevel != nullptr) outLevel->assign ((size_t) (length / decim + 1), -180.0f);
        if (last && outThreshold != nullptr) outThreshold->assign ((size_t) (length / decim + 1), -180.0f);
        float acc = -180.0f;
        for (int64_t i = 0; i < length; ++i)
        {
            DetectedHit h;
            if (det.processSample (audio[i], h))
            {
                Trigger t;
                t.position = h.position;
                t.velocity = h.velocity;
                t.ghost = h.ghost;
                out.push_back (t);
            }
            if (CandidateInfo c; det.takeCandidate (c)) { if (! last) cands.push_back (c); }
            Rejection r;
            const bool rejected = det.takeRejection (r);
            if (! last) continue;
            if (rejected && outRejected != nullptr) outRejected->push_back (r);
            acc = std::max (acc, det.getLevelDb());
            if ((i + 1) % decim == 0)
            {
                const auto k = (size_t) (i / decim);
                if (outLevel != nullptr) (*outLevel)[k] = acc;
                if (outThreshold != nullptr) (*outThreshold)[k] = det.getThresholdDb();
                acc = -180.0f;
            }
        }
        if (! last) model = learnFromCandidates (cands, ref, tmpl, labels, sampleRate);
    }
    if (outVelocityRefDb != nullptr) *outVelocityRefDb = ref;
    if (outTemplate != nullptr) *outTemplate = tmpl;
    if (outModel != nullptr) *outModel = model;
    return out;
}

//==============================================================================
namespace
{
    void putVarLen (std::vector<uint8_t>& o, uint32_t v)
    {
        uint8_t buf[5];
        int n = 0;
        buf[n++] = (uint8_t) (v & 0x7F);
        while ((v >>= 7) != 0) buf[n++] = (uint8_t) ((v & 0x7F) | 0x80);
        while (n > 0) o.push_back (buf[--n]);
    }
    void putBE32 (std::vector<uint8_t>& o, uint32_t v)
    {
        for (int s = 24; s >= 0; s -= 8) o.push_back ((uint8_t) (v >> s));
    }
    void putBE16 (std::vector<uint8_t>& o, uint16_t v)
    {
        o.push_back ((uint8_t) (v >> 8));
        o.push_back ((uint8_t) v);
    }
}

std::vector<uint8_t> writeMidiFile (std::vector<MidiNoteEvent> notes, double sampleRate, double bpm,
                                    int ppq, double noteLen, const std::string& trackName)
{
    std::vector<MidiBeatNote> b;
    b.reserve (notes.size());
    for (auto& n : notes) b.push_back ({ (double) n.samplePosition / sampleRate * bpm / 60.0, n.note, n.velocity });
    return writeMidiFileBeats (std::move (b), bpm, ppq, noteLen * bpm / 60.0, trackName);
}

std::vector<uint8_t> writeMidiFileBeats (std::vector<MidiBeatNote> notes, double bpm, int ppq,
                                         double noteLenBeats, const std::string& trackName)
{
    struct Ev { int64_t tick; int order; uint8_t a, b, c; };
    std::vector<Ev> evs;
    const auto lenTicks = (int64_t) std::max (1.0, noteLenBeats * ppq);
    for (auto& n : notes)
    {
        const auto t = std::max<int64_t> (0, (int64_t) std::llround (n.beat * ppq));
        const uint8_t note = (uint8_t) std::clamp (n.note, 0, 127);
        const uint8_t vel = (uint8_t) std::clamp (n.velocity, 1, 127);
        evs.push_back ({ t, 1, 0x99, note, vel });           // note on, channel 10
        evs.push_back ({ t + lenTicks, 0, 0x89, note, 0 });   // note off first at equal ticks
    }
    std::stable_sort (evs.begin(), evs.end(), [] (const Ev& x, const Ev& y)
                      { return x.tick != y.tick ? x.tick < y.tick : x.order < y.order; });

    std::vector<uint8_t> track;
    // tempo + time signature + name
    putVarLen (track, 0);
    track.insert (track.end(), { 0xFF, 0x03, (uint8_t) std::min<size_t> (trackName.size(), 127) });
    track.insert (track.end(), trackName.begin(), trackName.begin() + (long) std::min<size_t> (trackName.size(), 127));
    const auto usPerQuarter = (uint32_t) std::llround (60000000.0 / std::max (1.0, bpm));
    putVarLen (track, 0);
    track.insert (track.end(), { 0xFF, 0x51, 0x03, (uint8_t) (usPerQuarter >> 16), (uint8_t) (usPerQuarter >> 8), (uint8_t) usPerQuarter });
    putVarLen (track, 0);
    track.insert (track.end(), { 0xFF, 0x58, 0x04, 4, 2, 24, 8 });

    int64_t last = 0;
    for (auto& e : evs)
    {
        putVarLen (track, (uint32_t) std::max<int64_t> (0, e.tick - last));
        last = e.tick;
        track.insert (track.end(), { e.a, e.b, e.c });
    }
    putVarLen (track, 0);
    track.insert (track.end(), { 0xFF, 0x2F, 0x00 });

    std::vector<uint8_t> out;
    out.insert (out.end(), { 'M', 'T', 'h', 'd' });
    putBE32 (out, 6);
    putBE16 (out, 0);    // format 0 (single track)
    putBE16 (out, 1);
    putBE16 (out, (uint16_t) ppq);
    out.insert (out.end(), { 'M', 'T', 'r', 'k' });
    putBE32 (out, (uint32_t) track.size());
    out.insert (out.end(), track.begin(), track.end());
    return out;
}

} // namespace thruma
