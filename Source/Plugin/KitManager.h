// Editable sample-kit model (message thread). Loads standard WAV/AIFF files with JUCE, never
// modifies or copies the originals, and builds immutable thruma::Kit snapshots for the audio thread.
#pragma once

#include "Kit.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <map>
#include <mutex>

namespace thruma
{

class KitManager
{
public:
    struct LayerModel
    {
        float velLo = 0.0f, velHi = 1.0f;
        juce::Array<juce::File> files;
    };

    /** One extra microphone of a drum (room, overheads, sub...): its own layers / round robins and mix. */
    struct MicModel
    {
        juce::String name;
        std::vector<LayerModel> layers;
        float volumeDb = 0.0f, pan = 0.0f;
        bool mute = false;
        int output = -1;            // -1 = same output as the drum, else 0 = main, k = extra output k
        int group = 0;              // mixer group id (0 = none)
        bool isEmpty() const { for (auto& l : layers) if (! l.files.isEmpty()) return false; return true; }
    };

    struct SlotModel
    {
        std::vector<LayerModel> layers;   // the main mic
        juce::String micName;             // name of the main mic ("In", "Close"); empty = not named
        std::vector<MicModel> mics;       // extra mics, played with the same layer / round robin as the main mic
        /** Mic 0 = the main mic, 1.. = extra mics. */
        std::vector<LayerModel>& layersOf (int mic) { return mic >= 1 && mic <= (int) mics.size() ? mics[(size_t) mic - 1].layers : layers; }
        const std::vector<LayerModel>& layersOf (int mic) const { return mic >= 1 && mic <= (int) mics.size() ? mics[(size_t) mic - 1].layers : layers; }
        juce::String getMicName (int mic) const
        {
            if (mic >= 1 && mic <= (int) mics.size()) return mics[(size_t) mic - 1].name;
            return micName.isNotEmpty() ? micName : juce::String ("Main");
        }
        RoundRobinMode rrMode = RoundRobinMode::Cycle;
        int midiNote = 36;          // pads: -1 = none yet
        juce::String name;          // pads only (empty = "Pad N")
        float volumeDb = 0.0f;      // mixer
        float pan = 0.0f;           // -1 .. +1
        bool mute = false, solo = false;
        int output = 0;             // 0 = main, k = extra output k ("Out k+1")
        int group = 0;              // mixer group id (0 = none)
        // the main mic's own mix, under the drum's (used when the drum has extra mics)
        float mainVolumeDb = 0.0f, mainPan = 0.0f;
        bool mainMute = false;
        int mainOutput = -1;        // -1 = the drum's output
        int mainGroup = 0;
        bool expanded = false;      // MIXER shows the drum's mic strips
        bool isEmpty() const { for (auto& l : layers) if (! l.files.isEmpty()) return false; return true; }
    };

    KitManager();

    // --- model access (guarded; copy out for UI display) ---
    SlotModel getSlot (int instrument) const;
    void setSlot (int instrument, const SlotModel& s);
    /** "Snare", or a pad's name ("Cowbell", "Pad 3"). */
    juce::String getSlotName (int slot) const;
    void setSlotName (int slot, const juce::String& name);
    /** Pads in use (highest used pad + 1, counted from 0). */
    int getNumUsedPads() const;
    /** A MIDI note no other slot uses (prefers General MIDI percussion notes). */
    int findFreeMidiNote() const;
    /** Mixer settings only (volume / pan / mute / solo); no kit rebuild needed. */
    void setMix (int slot, float volumeDb, float pan, bool mute, bool solo);
    void setOutput (int slot, int output);
    juce::String getKitName() const;
    void setKitName (const juce::String& n);

    // --- editing helpers ---
    // (mic: 0 = the drum's main mic, 1.. = its extra mics.
    //  Mixer strips: 0 = the drum itself (all its mics), kMainMicStrip = its main mic, k = extra mic k.)
    static constexpr int kMainMicStrip = -1;
    /** Sort files into velocity layers by measured loudness (round-robin groups of similar level). */
    void assignFiles (int instrument, const juce::Array<juce::File>& files, int mic = 0);
    void addFilesToLayer (int instrument, int layer, const juce::Array<juce::File>& files, int mic = 0);
    void addLayer (int instrument, const juce::Array<juce::File>& files, int mic = 0);
    void removeLayer (int instrument, int layer, int mic = 0);
    void removeFile (int instrument, int layer, int fileIndex, int mic = 0);
    void autoDistributeVelocities (int instrument, int mic = 0);

    // --- mixer groups: strips in a group move together (volume / pan by the same amount, mute / solo alike) ---
    struct MixGroup
    {
        int id = 0;                 // > 0, never reused while the group exists
        juce::String name;
        juce::uint32 colour = 0;    // ARGB
        bool on = true;             // off = the strips keep their group but move on their own
    };
    static constexpr int kMaxGroups = 16;
    std::vector<MixGroup> getGroups() const;
    /** Returns the new group's id, or 0 when there are kMaxGroups already. */
    int addGroup (const juce::String& name);
    void renameGroup (int id, const juce::String& name);
    void setGroupOn (int id, bool on);
    /** Deletes the group; its strips become ungrouped. */
    void removeGroup (int id);
    /** Toms + Cymbals (new kits and projects saved before groups existed). */
    void setDefaultGroups();
    /** A strip: slot + mic (0 = the drum / pad's own strip, k = its extra mic k). */
    int getStripGroup (int slot, int mic) const;
    void setStripGroup (int slot, int mic, int groupId);
    /** Set a strip's volume / pan / mute / solo. linked: when its group is on, the group's other strips move by the
        same amount (volume in dB, pan) and take the same mute / solo. Returns true if other strips changed. */
    bool setStripMix (int slot, int mic, float volumeDb, float pan, bool mute, bool solo, bool linked);

    // --- mics (room, overheads, ...) ---
    /** Add an empty extra mic; returns its number (1..) or -1 when the drum has kMaxMics already. */
    int addMic (int instrument, const juce::String& name);
    void removeMic (int instrument, int mic);
    /** mic 0 names the main mic. */
    void renameMic (int instrument, int mic, const juce::String& name);
    /** mic: 1.. extra mic, kMainMicStrip = the main mic. */
    void setMicMix (int instrument, int mic, float volumeDb, float pan, bool mute);
    void setMicOutput (int instrument, int mic, int output);
    /** MIXER: show the drum's mic strips (saved with the project). */
    void setExpanded (int instrument, bool expanded);
    /** Load a .tde / .tci / audio files into a mic of a drum (mic -1 = a new mic named after the file). Returns the mic, -1 on error. */
    int loadMicFiles (int instrument, int mic, const juce::Array<juce::File>& files, juce::String& error);
    /** The mic word in a file name ("Kick 1 - Mixed - Room - Hit" -> "Room"), empty if none; 'groupKey' = the name
        without it (files of one drum's mics share it). */
    static juce::String findMicName (const juce::String& fileName, juce::String* groupKey = nullptr);
    /** Other mic files of the same drum next to 'f' (same folder and type, same name except the mic word),
        with 'f' itself; main mic (close / in / top...) first. Just 'f' when there are none. */
    static juce::Array<juce::File> findMicSiblings (const juce::File& f);
    /** Drums: remove the samples. Pads: remove the pad (name, note, mix); later pads move up one place. */
    void clearSlot (int instrument);
    void clearAll();

    /** Import every WAV in a folder tree, assigning files to instruments by name. Returns files assigned. */
    int importFolder (const juce::File& folder, juce::StringArray* unassigned = nullptr);

    // --- persistence (JSON referencing the original files) ---
    juce::var toVar() const;
    void fromVar (const juce::var& v);
    bool saveKitFile (const juce::File& f) const;
    bool loadKitFile (const juce::File& f);

    // --- audio ---
    /** Load (cached) a file at its native rate. Returns nullptr if unreadable. */
    SamplePtr loadSample (const juce::File& f);
    /** Load (cached) a file converted to the playback rate. */
    SamplePtr playbackSample (const juce::File& f, double rate);
    /** Decode (rate 0) or prepare at a playback rate several files at once, on several CPU cores; results are cached
        (and put in 'out' when given). */
    void loadInParallel (const juce::Array<juce::File>& files, double rate, std::map<juce::String, SamplePtr>* out = nullptr);
    /** Build an immutable kit at the given playback rate. Missing files are listed, not fatal. */
    std::unique_ptr<Kit> buildKit (double playbackRate, juce::StringArray* missing = nullptr);

    static bool isAudioFile (const juce::File& f);

    // --- TDE: one drum (all its velocity layers and round-robin samples) in one file ---
    static bool isTdeFile (const juce::File& f) { return f.hasFileExtension ("tde"); }
    /** Slate Trigger instrument (.tci): loads like a TDE (velocity layers + round robins). */
    static bool isTciFile (const juce::File& f) { return f.hasFileExtension ("tci"); }
    /** A one-drum file Thruma can load onto a drum: .tde or .tci. */
    static bool isDrumFile (const juce::File& f) { return isTdeFile (f) || isTciFile (f); }
    /** File-chooser pattern for those. */
    static juce::String drumFilePattern() { return "*.tde;*.tci"; }
    /** Samples inside a .tde / .tci are read straight from it (nothing is unpacked to disk). Such a sample is
        named like a file in a folder named after its container: "<Kick.tci>/Kick_v01_rr01.wav". */
    static juce::File containerOf (const juce::File& sample);
    /** The sample file, or the .tde / .tci it is stored in, exists. */
    static bool sampleExists (const juce::File& sample);
    /** A reader for a sample file or a sample inside a .tde / .tci (nullptr if unreadable). */
    std::unique_ptr<juce::AudioFormatReader> createReader (const juce::File& sample);
    /** Folder where loaded .tde files are unpacked (Documents/Thruma/TDE). */
    static juce::File getTdeLibraryFolder();
    /** Save a drum / pad: its sample files (copied as they are), velocity ranges and round-robin mode. */
    bool saveSlotTde (int slot, const juce::File& dest, juce::String& error);
    /** Save any set of layers (e.g. samples cut on the CREATE page) as a TDE; drum = instrument name or "Pad". */
    bool saveModelTde (const SlotModel& m, const juce::String& drum, const juce::String& name, const juce::File& dest, juce::String& error);
    /** Load a .tde (or .tci) onto a drum / pad (keeps its MIDI note and mixer settings). */
    bool loadSlotTde (int slot, const juce::File& tde, juce::String& error, bool setProgress = true, bool withMics = true);
    /** Load several .tde / .tci onto ONE drum / pad: the close mic (In, Close, Top... - or else the first file) is its
        main mic, every other file becomes one of its mics (named by its mic word, or else its file name; a TDE's own
        mics come along). One file: like loadSlotTde (its mic files from the folder come with it). Keeps the drum's
        MIDI note and mixer settings, and the settings of mics with the same name. 'error' may hold a note
        (e.g. files left out past the mic limit) even when it returns true. */
    bool loadSlotFiles (int slot, const juce::Array<juce::File>& files, juce::String& error, bool setProgress = true);
    /** Load a Slate Trigger .tci onto a drum / pad (samples are read from it into memory, nothing is unpacked),
        with its velocity layers and round robins. Files with several articulations use the first.
        withMics: the drum's other mic files next to it ("... - Room - ...") are loaded as its mics. */
    bool loadSlotTci (int slot, const juce::File& tci, juce::String& error, bool setProgress = true, bool withMics = true);
    /** Save every drum and pad that has samples into a folder, one "<kit> - <drum>.tde" each. Returns how many were saved. */
    int saveAllTde (const juce::File& folder, juce::StringArray& errors);
    /** Load several .tde / .tci files at once: each goes onto the drum it was saved from (Snare -> Snare; a TCI by its name);
        pads, and a second file for the same drum, go onto new pads. Returns how many were loaded. */
    int loadTdeFiles (const juce::Array<juce::File>& files, juce::StringArray& errors);

    // --- progress of a long load (any thread) ---
    enum class LoadPhase : int { None = 0, Samples = 1, Kit = 2 };
    void beginProgress (LoadPhase phase, int total) noexcept { progressDone.store (0); progressTotal.store (total); progressPhase.store ((int) phase); }
    void setProgressTotal (int total) noexcept { progressTotal.store (total); }
    void endProgress() noexcept { progressPhase.store (0); }
    LoadPhase getProgressPhase() const noexcept { return (LoadPhase) progressPhase.load(); }
    int getProgressDone() const noexcept { return progressDone.load(); }
    int getProgressTotal() const noexcept { return progressTotal.load(); }
    int countFiles() const;
    juce::AudioFormatManager& getFormatManager() { return formats; }

private:
    mutable std::recursive_mutex mutex;
public:
    /** Shutting down: loading stops at the next file (so the plugin can wait for the loader instead of
        abandoning it while it still uses this object). */
    void abortLoading() noexcept { aborting.store (true); }
    bool isAborting() const noexcept { return aborting.load(); }
private:
    std::atomic<bool> aborting { false };
    juce::AudioFormatManager formats;
    std::array<SlotModel, kNumKitSlots> slots;   // drums, then pads
    void givePadANote (int slot);
    /** The layers of a .tci (samples named "<tci>/<name>.wav"; no kit change). */
    bool readTciLayers (const juce::File& tci, std::vector<LayerModel>& layers, juce::String& error);
    /** The contents of a .tde as a slot (layers, mics, round robin; samples "<tde>/samples/..."; no kit change). */
    bool readTdeSlot (const juce::File& tde, SlotModel& out, juce::String& error);
    // where each sample of a .tci is (a few KB per file; samples are decoded one at a time from the file)
    struct TciCache;
    std::map<juce::String, std::shared_ptr<TciCache>> tciIndex;
    std::mutex tciMutex;
    std::shared_ptr<TciCache> getTci (const juce::File& tci, juce::String& error);
    void releaseTciCache() {}   // the index is small; kept
    static juce::Time sampleTime (const juce::File& f);
    juce::String kitName { "Untitled Kit" };
    std::vector<MixGroup> groups;
    int nextGroupId = 1;
    std::map<juce::String, std::pair<juce::Time, SamplePtr>> cache;   // path -> (mtime, sample)
    std::map<juce::String, SamplePtr> playCache;                       // path|rate -> resampled sample
    std::atomic<int> progressDone { 0 }, progressTotal { 0 }, progressPhase { 0 };
    void tick() noexcept { if (progressPhase.load (std::memory_order_relaxed) != 0) progressDone.fetch_add (1, std::memory_order_relaxed); }
};

} // namespace thruma
