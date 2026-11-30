#pragma once

#include "Debleed.h"
#include "HostBridge.h"
#include "KitManager.h"
#include "SampleMaker.h"
#include "LinkHub.h"
#include "Parameters.h"
#include "Rcu.h"
#include "ReplaceEngine.h"
#include "Triggers.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <limits>
#include <juce_audio_utils/juce_audio_utils.h>

namespace thruma
{

/** Detection knowledge learned by Analyze, applied to live detection. */
struct LiveDetectionModel
{
    float refDb = -150.0f;
    SpectralTemplate tmpl;
    DrumModel model;   // learned drum / bleed sound (and the user's corrections)
};

struct PreviewItem
{
    SamplePtr sample;
    float gain = 1.0f;
};

/** Pre-allocated capture of the incoming audio on the host timeline (for the waveform editor/analysis). */
struct CaptureBuffer
{
    static constexpr int kChannels = 3;   // 0 = target (mono), 1/2 = reference candidates
    std::array<std::vector<float>, kChannels> data;
    std::atomic<int64_t> origin { -1 };   // host timeline position of index 0
    std::atomic<int64_t> length { 0 };    // highest written index + 1
    std::atomic<int64_t> firstIndex { 0 }; // first index actually recorded (the start is pre-roll room)
    int64_t capacity = 0;
    double sampleRate = 0.0;
    bool hasRef = false;
};

class ThrumaProcessor : public juce::AudioProcessor,
                        private juce::AudioProcessorValueTreeState::Listener,
                        private juce::AsyncUpdater,
                        private juce::Timer
{
public:
    ThrumaProcessor();
    ~ThrumaProcessor() override;

    //== AudioProcessor ===========================================================
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Thruma"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //== UI-facing API (message thread) ============================================
    juce::AudioProcessorValueTreeState apvts;
    juce::UndoManager& getUndoManager() { return undoManager; }

    KitManager& getKitManager() { return kitManager; }
    void rebuildKit (bool userChange = true);   // userChange: the project needs saving
    /** Long kit edits (loading samples, importing a kit folder, loading a kit file) run off the message thread,
        then the kit is rebuilt; onDone runs on the message thread. Jobs run one after another. */
    void runKitJob (std::function<void (KitManager&)> job, std::function<void()> onDone = {});
    bool isLoadingKit() const { return pendingKitJobs.load() > 0; }

    // --- MIDI learn: the next note that comes in becomes this drum's note ---
    void startMidiLearn (int slot) { learnTarget = slot; learnArmed.store (slot >= 0); }
    void cancelMidiLearn() { learnArmed.store (false); learnTarget = -1; }
    /** The drum waiting for a note, or -1. */
    int getMidiLearnSlot() const { return learnArmed.load() ? learnTarget : -1; }
    /** Counts finished learns (the UI shows the result when it changes); the last one's drum and note. */
    juce::uint32 getLearnCount() const { return learnCount; }
    std::pair<int, int> getLastLearned() const { return { lastLearnedSlot, lastLearnedNote }; }
    /** The last MIDI note that came in, the drum it played (-1 = none on that note), and a running count. */
    struct MidiInMonitor { std::atomic<int> note { -1 }, slot { -1 }; std::atomic<juce::uint32> count { 0 }; };
    const MidiInMonitor& getMidiInMonitor() const { return midiInMonitor; }
    juce::StringArray getMissingSampleFiles() const { return missingFiles; }
    double getCurrentSampleRate() const { return currentRate; }

    // listening (always on while the host plays) & editing
    void clearCapture();
    void clearAll();   // triggers + recorded audio, back to live detection

    /** Finalized: the current notes are kept and played back exactly; nothing is re-detected or re-recorded. */
    bool isFinalized() const { return (int) apvts.getRawParameterValue (ids::repSource)->load() == (int) TriggerSource::Edited; }
    void setFinalized (bool shouldBeFinalized);

    /** Load an audio file of this drum track (starting at the song start), detect its hits and finalize them. */
    void importAudio (const juce::File& file, std::function<void (const juce::String& message)> onDone);
    const CaptureBuffer& getCapture() const { return capture; }
    const std::vector<float>& getStoredOverview() const { return storedOverview; }   // min/max pairs per kOverviewBin
    int64_t getStoredOverviewOrigin() const { return storedOverviewOrigin; }
    static constexpr int kOverviewBin = 256;

    TriggerList& getTriggers() { return triggers; }
    /** Host beat (quarter notes) for a timeline sample position, from the recorded beat map. */
    double beatAt (int64_t timelinePos) const;
    void publishTriggers();
    /** Replace the trigger list as one undoable step. A user edit marks changed triggers as locked
        (live re-detection keeps them). */
    void commitTriggerEdit (std::vector<Trigger> newList, const juce::String& actionName, bool userEdit = true,
                            const std::vector<UserLabel>* replaceLabels = nullptr, bool joinLastStep = false);

    /** The user's corrections, on the song timeline: notes added (the drum) and auto notes deleted (bleed).
        Thruma learns from them; deleted notes stay deleted when it re-analyses. Message thread. */
    const std::vector<UserLabel>& getUserLabels() const { return userLabels; }
    void setUserLabels (std::vector<UserLabel> l);   // used by undo / redo and state restore
    juce::String getLearnSummary() const;
    juce::String getLearnStatus() const { return learnStatus; }
    bool isAnalysing() const { return analysing.load(); }
    bool exportMidi (const juce::File& file) const;
    double getLastBpm() const { return lastBpm.load(); }
    int64_t getPlayheadPosition() const { return playhead.load(); }
    bool isTransportPlaying() const { return transportPlaying.load(); }
    /** 0 = stopped, 1 = following the host transport, 2 = host gives no usable position: own clock. */
    int getTransportMode() const { return transportMode.load(); }

    void previewSample (const juce::File& file);
    /** Player / pads: play a kit slot now, at full level whatever the Blend (message thread). */
    void auditionSlot (int slot, float velocity);

    // --- CREATE page: recordings being cut into samples (kept while the plugin is open; message thread) ---
    std::vector<std::shared_ptr<MakerSource>> makerSources;
    SliceSettings makerSettings;
    int makerSelected = -1;
    /** The track audio Thruma has heard / imported / analysed (REPLACE's waveform), as a source. */
    bool getTrackAudio (MakerSource& out) const;
    /** Play a piece of audio (a cut sample) through the preview voice. */
    void previewAudio (std::vector<std::vector<float>> audio, double sampleRate);
    /** Which sample each kit slot played last (Player highlights, Samples page). */
    const HitMonitor& getHitMonitor() const { return hitMonitor; }
    /** MIXER: volume / pan / mute / solo per kit slot (from the kit model), and per-slot meters. */
    void syncMixer (bool userChange = true);
    /** Tell the host the plugin's settings changed (so the project saves them). Any thread. */
    void markStateChanged();
    SlotMixer& getMixer() { return mixer; }

    // --- offline analysis: the whole track (from the host) or an imported file ---
    enum class OfflineSource { None, HostTrack, Heard, File };
    OfflineSource getOfflineSource() const { return offlineSource; }
    juce::String getOfflineName() const { return offlineName; }
    /** Analyze: the whole track straight from the host where the host allows it (RAVENYR), otherwise what has
        been heard so far. Result is finalized; changing detection settings re-analyses it automatically. */
    void analyseTrack (std::function<void (const juce::String& message)> onDone);
    bool canReadHostTrack() const { return hostBridge.isAvailable() && hostBridge.knowsTrack(); }
    bool canControlHostTransport() const { return hostBridge.isAvailable(); }
    /** Message from the latest automatic re-analysis (empty if none); the counter changes with each one. */
    juce::String getOfflineMessage() const { return offlineMessage; }
    int getOfflineMessageCount() const { return offlineMessageCount; }

    /** Ruler click: play from this timeline position (in-plugin preview of imported audio, or the host's
        transport where the host allows it). Returns an explanation when it cannot. */
    juce::String locateTo (int64_t timelinePos);   // empty = done, else why not
    /** Play / stop: the imported audio inside the plugin, otherwise the host transport (where allowed). */
    bool canTogglePlay() const { return offlineSource == OfflineSource::File || canControlHostTransport(); }
    void togglePlay();
    bool isPlayingNow() const { return previewPlaying.load() || (canControlHostTransport() && hostBridge.isHostPlaying()); }
    bool isPreviewPlaying() const { return previewPlaying.load(); }

    // --- MIDI file: plays the kit in time with the host, no analysis ---
    bool importMidiFile (const juce::File& file, juce::String& message);
    void clearMidiFile();
    juce::String getMidiFileName() const { return midiFileName; }
    int getMidiFileNoteCount() const;
    /** MIDI is playing the kit right now (audio tracking / replacing paused). */
    bool isMidiDriving() const { return midiDriving.load(); }

    /** Detection level / threshold history on the host timeline (one value per kEnvBin samples). */
    static constexpr int kEnvBin = DetectionScope::kDecim;
    const std::vector<float>& getEnvelopeLevel() const { return envLevel; }

    /** Possible hits that were not used (dim trigger points on the lane), on the song timeline, sorted. Message thread. */
    struct TriggerPoint { int64_t position = 0; float velocity = 0, peakDb = -150, thresholdDb = -150; RejectReason reason = RejectReason::None; };
    const std::vector<TriggerPoint>& getTriggerPoints() const { return triggerPoints; }
    static juce::String describe (const TriggerPoint& p);
    const std::vector<float>& getEnvelopeThreshold() const { return envThreshold; }
    float getCurrentThresholdDb() const;
    /** Host-timeline position = scope (engine) position + this offset. */
    int64_t getScopeToTimelineOffset() const { return scopeOffset.load (std::memory_order_relaxed); }
    float getCurrentReferenceDb() const;

    void updateTrackProperties (const TrackProperties& properties) override;
    juce::String getTrackName() const { return trackName; }

    // debleed
    float getDebleedMeterDb (int band) const { return debleed.getMeterDb (band); }
    bool isDebleedActive() const { return configuredDebleed; }
    float getDebleedMeterHz (int band) const { return debleed.getMeterBandHz (band); }
    bool hasDebleedModel() const { return debleedModelPublisher.getLatest() != nullptr; }

    // linked instances (every instance shares its track under the DAW track name)
    void setPublishName (const juce::String& name);
    juce::String getPublishName() const { return publishName; }
    juce::StringArray getOtherTrackNames() const;
    void setLinkedSourceName (const juce::String& name);
    juce::String getLinkedSourceName() const { return linkedSourceName; }
    bool isLinkSynced() const { return linkSynced.load(); }
    bool isSidechainConnected() const { return sidechainChannels.load() > 0; }

    const DetectionScope& getScope() const { return replace.getScope(); }

    // meters / activity
    std::atomic<float> inputPeak { 0.0f }, outputPeak { 0.0f };
    std::atomic<int> hitCounter { 0 };
    std::atomic<float> lastHitVelocity { 0.0f };

    int getUiTab() const { return uiTab; }
    void setUiTab (int t) { uiTab = t; }

private:
    void parameterChanged (const juce::String& id, float) override;
    void handleAsyncUpdate() override;
    void timerCallback() override;

    void configureEngines();   // apply lookahead / debleed / link configuration (audio suspended)
    void updateLatency();
    void readParameters (ReplaceSettings& rs, DebleedSettings& ds, ReferenceSource& ref, bool& midiOutOn) const;
    void processChunk (juce::AudioBuffer<float>& buffer, int start, int n, juce::MidiBuffer& midiIn,
                       juce::MidiBuffer& midiOutBuf, const juce::Optional<juce::AudioPlayHead::PositionInfo>& pos, int64_t chunkTimeline);
    void allocateCapture();
    void buildStoredOverview();
    void drainHitLog();
    void maybeAutoLearn();

    // --- engines (audio thread) ---
    ReplaceEngine replace;
    DebleedProcessor debleed;
    SampleEngine previewEngine;
    HitMonitor hitMonitor;
    SlotMixer mixer;
    struct Audition { int slot; float velocity; };
    std::array<Audition, 32> auditionQueue {};
    juce::AbstractFifo auditionFifo { 32 };
    std::array<DelayLine, 2> linkDelayLines;

    // --- published immutable data ---
    RcuPublisher<Kit> kitPublisher;
    RcuPublisher<TriggerSnapshot> triggerPublisher;
    RcuPublisher<DebleedModel> debleedModelPublisher;
    RcuPublisher<LiveDetectionModel> liveModelPublisher;
    RcuPublisher<PreviewItem> previewPublisher;
    uint64_t appliedDebleedModelSeq = 0, appliedLiveModelSeq = 0, playedPreviewSeq = 0;

    // --- configuration (changed with audio suspended) ---
    double currentRate = 48000.0;
    int maxBlock = 512, mainChannels = 2;
    float configuredLookaheadMs = 10.0f;
    bool configuredDebleed = false, configuredLinked = false;
    int linkDelay = 0;
    std::atomic<int> sidechainChannels { 0 };
    bool prepared = false;

    // --- audio thread scratch ---
    std::vector<float> refBuf, monoBuf, auditionBuf;
    std::array<MidiTrigger, 128> midiTriggers {};
    struct PendingNote { int samplesUntil; int note; int velocity; bool on; };
    std::array<PendingNote, 512> pendingNotes {};
    int numPending = 0;
    int64_t internalTimeline = 0;
    std::vector<float> envLevel, envThreshold;
    static constexpr int kBeatBin = 512;
    std::vector<double> beatMap;   // host beat position (quarter notes) per kBeatBin samples of the history; NaN = unknown
    int64_t lastScopePoint = 0, lastScopeEvent = 0;
    // possible hits not used: audio thread -> message thread
    static constexpr int kPointFifo = 512;
    std::array<TriggerPoint, kPointFifo> pointEvents {};
    juce::AbstractFifo pointFifo { kPointFifo };
    std::vector<TriggerPoint> triggerPoints;   // message thread
    std::vector<UserLabel> userLabels;         // message thread
    int lastLearnUserDrum = 0, lastLearnUserBleed = 0;
    juce::String pointsKey;                    // detection settings the live points were found with
    void drainTriggerPoints();
    void addTriggerPoint (const TriggerPoint& p);
    std::atomic<int64_t> scopeOffset { 0 };
    juce::String trackName;
    bool blockHasBeat = false;
    double blockBeat = 0.0, blockBeatsPerSample = 0.0;
    int64_t blockTimeline = 0;
    Instrument lastInstrument = Instrument::Count;
    ReplaceSettings lastReplaceSettings;
    DebleedSettings lastDebleedSettings;
    bool settingsValid = false;

    // --- capture ---
    CaptureBuffer capture;
    // live hit log: audio thread -> editor (spans that became final + hits inside them)
    struct LogEvent { int64_t a = 0, b = 0; float velocity = 0; bool isHit = false, ghost = false; };
    static constexpr int kLogSize = 8192;
    std::array<LogEvent, kLogSize> logEvents {};
    juce::AbstractFifo logFifo { kLogSize };
    struct HeldHit { int64_t pos; float velocity; bool ghost; };
    std::array<HeldHit, 256> heldHits {};
    int numHeld = 0;
    int64_t logFinal = 0, logExpectedNext = -1, logPendingEnd = 0;
    // automatic learning
    int64_t lastLearnLength = 0;
    int lastLearnInstrument = -1;
    juce::String learnStatus;
    std::vector<float> storedOverview;
    int64_t storedOverviewOrigin = 0;

    // --- message-thread state ---
    KitManager kitManager;
    juce::StringArray missingFiles;
    TriggerList triggers;
    juce::UndoManager undoManager { 30000, 100 };
    std::atomic<bool> analysing { false };
    juce::String publishName, linkedSourceName;
    std::atomic<int> publishId { -1 }, linkedId { -1 };
    std::atomic<bool> linkSynced { false };
    std::atomic<double> lastBpm { 120.0 };
    std::atomic<int64_t> playhead { 0 };
    std::atomic<bool> transportPlaying { false };
    std::atomic<int> transportMode { 0 };
    int64_t lastHostTime = std::numeric_limits<int64_t>::min(), lastLoudBlockTime = -1000000000LL;
    int lastHostBlock = 0, lastActiveMode = 0;
    bool blockPlaying = false, hostTimelineSeen = false;
    std::atomic<bool> ownClockRecorded { false };   // the history was recorded on Thruma's own clock
    int uiTab = 1;   // REPLACE
    std::unique_ptr<juce::ThreadPool> workers;
    std::unique_ptr<juce::ThreadPool> kitLoader;   // one job at a time
    std::atomic<int> pendingKitJobs { 0 };
    std::atomic<bool> learnArmed { false };
    std::atomic<int> learnedNote { -1 };     // audio thread -> timer
    int learnTarget = -1, lastLearnedSlot = -1, lastLearnedNote = -1;   // message thread
    juce::uint32 learnCount = 0;
    MidiInMonitor midiInMonitor;

    HostBridge hostBridge;
    OfflineSource offlineSource = OfflineSource::None;
    juce::String offlineName, offlineMessage, analysedKey;
    int offlineMessageCount = 0;
    std::shared_ptr<const std::vector<float>> offlineAudio;   // at currentRate, starting at offlineOrigin
    int64_t offlineOrigin = 0;
    float offlineRefDb = -20.0f;
    double reanalyseAt = 0.0;
    void installOfflineAudio (std::shared_ptr<const std::vector<float>> audio, int64_t origin, const juce::String& name,
                              OfflineSource src, std::function<void (const juce::String&)> onDone, bool restoreOnly = false);
    std::shared_ptr<const std::vector<float>> readAudioFile (const juce::File& file, juce::String& error);
    /** initial: commit the notes and finalize. restoreOnly: a reopened project - show the audio and its
        waveform again but keep the saved notes. Otherwise: re-analysis after a settings change. */
    void runOfflineAnalysis (bool initial, std::function<void (const juce::String&)> onDone, bool restoreOnly = false);
    juce::String offlinePath;          // imported file (saved with the project, reloaded on open)
    OfflineSource pendingRestore = OfflineSource::None;
    void restoreOfflineAudio();
    void dropOfflineAudio();
    juce::String detectionSettingsKey() const;
    std::atomic<bool> previewPlaying { false };
    std::atomic<int64_t> previewPos { 0 };
    std::atomic<bool> previewMode { false };
    bool hostReportsPlayFlag = false;   // audio thread
    int64_t samplesSinceMidi = std::numeric_limits<int32_t>::max();   // audio thread
    std::atomic<bool> midiDriving { false };
    std::atomic<int> midiFileNotes { 0 };
    std::atomic<bool> stateChanged { false };   // imported audio loaded: the stopped playhead is the preview position

    struct MidiSequence { std::vector<MidiBeatNote> notes; };   // sorted by beat
    RcuPublisher<MidiSequence> midiSeqPublisher;
    juce::MemoryBlock midiFileData;
    juce::String midiFileName;
    bool loadMidiFileData (const juce::MemoryBlock& data, const juce::String& name, juce::String& message);

    JUCE_DECLARE_WEAK_REFERENCEABLE (ThrumaProcessor)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ThrumaProcessor)
};

} // namespace thruma
