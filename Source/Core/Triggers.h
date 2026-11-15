// Editable trigger lists, offline take analysis and Standard MIDI File export.
#pragma once

#include "TransientDetector.h"

#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>

namespace thruma
{

/** A user correction: a note the user added (this is the drum) or deleted (this is bleed). */
struct UserLabel
{
    int64_t position = 0;
    bool isDrum = true;
    bool operator== (const UserLabel& o) const noexcept { return position == o.position && isDrum == o.isDrum; }
};

struct Trigger
{
    int64_t  position = 0;   // sample index on the capture / host timeline
    float    velocity = 1.0f; // 0..1
    bool     ghost = false;
    uint32_t id = 0;
    bool     locked = false;   // added/changed by the user: live re-detection never removes it

    bool operator== (const Trigger& o) const noexcept
    {
        return position == o.position && ! (velocity < o.velocity) && ! (o.velocity < velocity) && ghost == o.ghost && id == o.id && locked == o.locked;
    }
};

/** Sorted list of triggers with stable ids. Editing happens on the message thread only;
    the audio thread receives immutable snapshots (see TriggerSnapshot). */
class TriggerList
{
public:
    const std::vector<Trigger>& getAll() const noexcept { return triggers; }
    size_t size() const noexcept { return triggers.size(); }

    uint32_t add (int64_t position, float velocity, bool ghost = false);
    void     addWithId (const Trigger& t);
    bool     remove (uint32_t id);
    bool     move (uint32_t id, int64_t newPosition);
    bool     setVelocity (uint32_t id, float velocity);
    const Trigger* find (uint32_t id) const noexcept;
    /** Nearest trigger within +-tolerance samples, or nullptr. */
    const Trigger* findNearest (int64_t position, int64_t tolerance) const noexcept;
    void clear() { triggers.clear(); }
    /** Remove triggers in [from, to) that the user has not edited. Returns the number removed. */
    size_t removeUnlockedInRange (int64_t from, int64_t to);
    void setAll (std::vector<Trigger> t);

    /** Index of the first trigger with position >= p. */
    size_t lowerBound (int64_t p) const noexcept;

    std::vector<uint8_t> serialise() const;
    bool deserialise (const uint8_t* data, size_t size);

private:
    void sort();
    std::vector<Trigger> triggers;
    uint32_t nextId = 1;
};

/** Immutable copy for the audio thread. */
struct TriggerSnapshot
{
    std::vector<Trigger> triggers;   // sorted by position
    std::vector<int64_t> deleted;    // where the user deleted a note Thruma found (sorted)
    size_t lowerBound (int64_t p) const noexcept;
    /** A user-edited (locked) note within +-range of p? */
    bool lockedNear (int64_t p, int64_t range) const noexcept
    {
        for (size_t i = lowerBound (p - range); i < triggers.size() && triggers[i].position <= p + range; ++i)
            if (triggers[i].locked) return true;
        return false;
    }
    bool deletedNear (int64_t p, int64_t range) const noexcept
    {
        auto it = std::lower_bound (deleted.begin(), deleted.end(), p - range);
        return it != deleted.end() && *it <= p + range;
    }
};

/** Offline detection over a whole take with take-normalised velocities (two passes). */
std::vector<Trigger> analyseTake (const float* audio, int64_t length, double sampleRate,
                                  const DetectorSettings& settings, float* outVelocityRefDb = nullptr,
                                  SpectralTemplate* outTemplate = nullptr,
                                  std::vector<float>* outLevelDb = nullptr, std::vector<float>* outThresholdDb = nullptr,
                                  int envelopeDecimation = 64, std::vector<Rejection>* outRejected = nullptr,
                                  const std::vector<UserLabel>* labels = nullptr, DrumModel* outModel = nullptr);

/** Learn what the drum and its bleed sound like from one pass's candidates (and the user's labels). */
DrumModel learnFromCandidates (const std::vector<CandidateInfo>& cands, float refDb, const SpectralTemplate& tmpl,
                               const std::vector<UserLabel>* labels, double sampleRate);

/** A minimal Standard MIDI File (format 0, channel 10) writer. */
struct MidiNoteEvent
{
    int64_t samplePosition;
    int note;
    int velocity;   // 1..127
};

std::vector<uint8_t> writeMidiFile (std::vector<MidiNoteEvent> notes, double sampleRate, double bpm,
                                    int ppq = 960, double noteLengthSeconds = 0.05,
                                    const std::string& trackName = "Thruma");

/** Notes already placed in beats (quarter notes from the start of the song). Preferred: matches the DAW's grid
    exactly, including tempo changes. */
struct MidiBeatNote
{
    double beat;
    int note;
    int velocity;
};
std::vector<uint8_t> writeMidiFileBeats (std::vector<MidiBeatNote> notes, double bpm, int ppq = 960,
                                         double noteLengthBeats = 0.1, const std::string& trackName = "Thruma");

inline int velocityToMidi (float v) noexcept
{
    const int m = (int) (v * 127.0f + 0.5f);
    return m < 1 ? 1 : (m > 127 ? 127 : m);
}

} // namespace thruma
