#include "KitManager.h"
#include "TciReader.h"

#include <thread>

namespace thruma
{

namespace
{
    // "samples/001_x.flac" for "<kit.tde>/samples/001_x.flac"
    juce::String entryName (const juce::File& f, const juce::File& container)
    {
        return f.getFullPathName().substring (container.getFullPathName().length() + 1).replaceCharacter ('\\', '/');
    }
}


KitManager::KitManager()
{
    formats.registerBasicFormats();   // WAV, AIFF (+ FLAC/OGG where JUCE provides them)
    for (int i = 0; i < kNumInstruments; ++i)
        slots[(size_t) i].midiNote = getProfile ((Instrument) i).defaultMidiNote;
    for (int i = kNumInstruments; i < kNumKitSlots; ++i)
        slots[(size_t) i].midiNote = -1;
    setDefaultGroups();
}

namespace
{
    const juce::uint32 kGroupColours[] = { 0xff4fa3e0, 0xffe0a64f, 0xff8bd17c, 0xffd46fd6, 0xffe06a6a, 0xff6fd6c8, 0xffc9c36a, 0xff9a8cf0 };
}

std::vector<KitManager::MixGroup> KitManager::getGroups() const
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    return groups;
}

int KitManager::addGroup (const juce::String& name)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if ((int) groups.size() >= kMaxGroups) return 0;
    MixGroup g;
    g.id = nextGroupId++;
    g.name = name.trim().isNotEmpty() ? name.trim() : "Group " + juce::String ((int) groups.size() + 1);
    g.colour = kGroupColours[(size_t) (g.id - 1) % std::size (kGroupColours)];
    groups.push_back (g);
    return g.id;
}

void KitManager::renameGroup (int id, const juce::String& name)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    for (auto& g : groups) if (g.id == id && name.trim().isNotEmpty()) g.name = name.trim();
}

void KitManager::setGroupOn (int id, bool on)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    for (auto& g : groups) if (g.id == id) g.on = on;
}

void KitManager::removeGroup (int id)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    groups.erase (std::remove_if (groups.begin(), groups.end(), [id] (const MixGroup& g) { return g.id == id; }), groups.end());
    for (auto& s : slots)
    {
        if (s.group == id) s.group = 0;
        if (s.mainGroup == id) s.mainGroup = 0;
        for (auto& m : s.mics) if (m.group == id) m.group = 0;
    }
}

void KitManager::setDefaultGroups()
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    for (auto& g : std::vector<MixGroup> (groups)) removeGroup (g.id);
    nextGroupId = 1;
    const int toms = addGroup ("Toms"), cymbals = addGroup ("Cymbals");
    for (auto i : { Instrument::Tom1, Instrument::Tom2, Instrument::Tom3, Instrument::Tom4 }) slots[(size_t) i].group = toms;
    for (auto i : { Instrument::HiHat, Instrument::Crash, Instrument::Crash2, Instrument::Ride, Instrument::China, Instrument::Splash })
        slots[(size_t) i].group = cymbals;
}

int KitManager::getStripGroup (int slot, int mic) const
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (slot < 0 || slot >= kNumKitSlots) return 0;
    const auto& s = slots[(size_t) slot];
    if (mic >= 1 && mic <= (int) s.mics.size()) return s.mics[(size_t) mic - 1].group;
    if (mic == kMainMicStrip) return s.mainGroup;
    return mic == 0 ? s.group : 0;
}

void KitManager::setStripGroup (int slot, int mic, int id)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (slot < 0 || slot >= kNumKitSlots) return;
    bool known = id == 0;
    for (auto& g : groups) known = known || g.id == id;
    if (! known) return;
    auto& s = slots[(size_t) slot];
    if (mic >= 1 && mic <= (int) s.mics.size()) s.mics[(size_t) mic - 1].group = id;
    else if (mic == kMainMicStrip) s.mainGroup = id;
    else if (mic == 0) s.group = id;
}

bool KitManager::setStripMix (int slot, int mic, float volumeDb, float pan, bool mute, bool solo, bool linked)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (slot < 0 || slot >= kNumKitSlots) return false;
    auto& s = slots[(size_t) slot];
    const bool isMain = mic == kMainMicStrip;
    const bool isMic = (mic >= 1 && mic <= (int) s.mics.size()) || isMain;
    // the strip's own values (volume: -100 = -inf)
    float* vol = isMain ? &s.mainVolumeDb : isMic ? &s.mics[(size_t) mic - 1].volumeDb : &s.volumeDb;
    float* pn  = isMain ? &s.mainPan : isMic ? &s.mics[(size_t) mic - 1].pan : &s.pan;
    bool*  mu  = isMain ? &s.mainMute : isMic ? &s.mics[(size_t) mic - 1].mute : &s.mute;
    const int gid = isMain ? s.mainGroup : isMic ? s.mics[(size_t) mic - 1].group : s.group;
    auto eff = [] (float db) { return juce::jmax (-60.0f, db); };   // -inf counts as the bottom of the fader
    const float dDb = eff (volumeDb) - eff (*vol), dPan = pan - *pn;
    const bool muteChanged = mute != *mu, soloChanged = ! isMic && solo != s.solo;
    *vol = juce::jlimit (-100.0f, 12.0f, volumeDb);
    *pn = juce::jlimit (-1.0f, 1.0f, pan);
    *mu = mute;
    if (! isMic) s.solo = solo;

    bool groupOn = false;
    for (auto& g : groups) if (g.id == gid) groupOn = g.on;
    if (! linked || gid == 0 || ! groupOn) return false;
    bool changed = false;
    auto move = [&] (float& v, float& p, bool& m, bool* so)
    {
        if (dDb != 0.0f)
        {
            const float nv = juce::jlimit (-60.0f, 12.0f, eff (v) + dDb);
            v = nv <= -59.9f ? -100.0f : nv;
        }
        p = juce::jlimit (-1.0f, 1.0f, p + dPan);
        if (muteChanged) m = mute;
        if (soloChanged && so != nullptr) *so = solo;
        changed = true;
    };
    for (int i = 0; i < kNumKitSlots; ++i)
    {
        auto& o = slots[(size_t) i];
        if (o.group == gid && ! (i == slot && ! isMic)) move (o.volumeDb, o.pan, o.mute, &o.solo);
        if (o.mainGroup == gid && ! o.mics.empty() && ! (i == slot && isMain)) move (o.mainVolumeDb, o.mainPan, o.mainMute, nullptr);
        for (int k = 0; k < (int) o.mics.size(); ++k)
            if (o.mics[(size_t) k].group == gid && ! (i == slot && isMic && ! isMain && k == mic - 1))
                move (o.mics[(size_t) k].volumeDb, o.mics[(size_t) k].pan, o.mics[(size_t) k].mute, nullptr);
    }
    return changed;
}

juce::String KitManager::getSlotName (int i) const
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (i >= 0 && i < kNumInstruments) return getInstrumentName ((Instrument) i);
    if (! isPadSlot (i)) return {};
    const auto& n = slots[(size_t) i].name;
    return n.isNotEmpty() ? n : "Pad " + juce::String (i - kNumInstruments + 1);
}

void KitManager::setSlotName (int i, const juce::String& name)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (isPadSlot (i)) slots[(size_t) i].name = name.trim();
}

void KitManager::setMix (int i, float volumeDb, float pan, bool mute, bool solo)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (i < 0 || i >= kNumKitSlots) return;
    auto& s = slots[(size_t) i];
    s.volumeDb = juce::jlimit (-100.0f, 12.0f, volumeDb);
    s.pan = juce::jlimit (-1.0f, 1.0f, pan);
    s.mute = mute;
    s.solo = solo;
}

void KitManager::setOutput (int i, int output)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (i >= 0 && i < kNumKitSlots) slots[(size_t) i].output = juce::jmax (0, output);
}

int KitManager::getNumUsedPads() const
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    int used = 0;
    for (int p = 0; p < kNumPads; ++p)
        if (! slots[(size_t) (kNumInstruments + p)].isEmpty() || slots[(size_t) (kNumInstruments + p)].name.isNotEmpty()) used = p + 1;
    return used;
}

int KitManager::findFreeMidiNote() const
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    auto used = [this] (int n) { for (auto& s : slots) if (s.midiNote == n) return true; return false; };
    // General MIDI percussion first (cowbell, tambourine, 2nd crash, splash, chinese, ...), then the rest
    for (int n : { 56, 54, 57, 55, 52, 53, 59, 39, 37, 40, 34, 33, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 75, 76, 77, 81 })
        if (! used (n)) return n;
    for (int n = 27; n < 128; ++n) if (! used (n)) return n;
    return -1;
}

void KitManager::givePadANote (int i)
{
    if (isPadSlot (i) && slots[(size_t) i].midiNote < 0) slots[(size_t) i].midiNote = findFreeMidiNote();
}

bool KitManager::isAudioFile (const juce::File& f)
{
    return f.existsAsFile() && f.hasFileExtension ("wav;wave;aif;aiff;flac");
}

KitManager::SlotModel KitManager::getSlot (int i) const
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    return slots[(size_t) juce::jlimit (0, kNumKitSlots - 1, i)];
}

void KitManager::setSlot (int i, const SlotModel& s)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    slots[(size_t) juce::jlimit (0, kNumKitSlots - 1, i)] = s;
}

juce::String KitManager::getKitName() const { std::lock_guard<std::recursive_mutex> l (mutex); return kitName; }
void KitManager::setKitName (const juce::String& n) { std::lock_guard<std::recursive_mutex> l (mutex); kitName = n; }

SamplePtr KitManager::loadSample (const juce::File& f)
{
    if (aborting.load()) return nullptr;
    const auto key = f.getFullPathName();
    const auto mtime = sampleTime (f);
    {
        std::lock_guard<std::recursive_mutex> l (mutex);
        if (auto it = cache.find (key); it != cache.end() && it->second.first == mtime) { tick(); return it->second.second; }
    }
    // decode without holding the lock (the UI keeps reading the kit while samples load)
    auto reader = createReader (f);
    tick();
    if (reader == nullptr || reader->lengthInSamples <= 0) return nullptr;

    const int len = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * 30.0));  // cap 30 s
    const int nch = (int) juce::jmin (2u, reader->numChannels);
    juce::AudioBuffer<float> buf (nch, len);
    reader->read (&buf, 0, len, 0, true, nch > 1);

    std::vector<std::vector<float>> ch ((size_t) nch);
    for (int c = 0; c < nch; ++c)
        ch[(size_t) c].assign (buf.getReadPointer (c), buf.getReadPointer (c) + len);

    auto s = SampleData::create (key.toStdString(), f.getFileNameWithoutExtension().toStdString(), std::move (ch), reader->sampleRate);
    std::lock_guard<std::recursive_mutex> l (mutex);
    cache[key] = { mtime, s };
    return s;
}

void KitManager::assignFiles (int inst, const juce::Array<juce::File>& files, int mic)
{
    std::vector<SamplePtr> samples;
    std::map<const SampleData*, juce::File> back;
    for (auto& f : files)   // loading happens outside the lock
        if (auto s = loadSample (f)) { samples.push_back (s); back[s.get()] = f; }
    auto layers = buildLayersByLoudness (samples);

    std::lock_guard<std::recursive_mutex> l (mutex);
    givePadANote (inst);
    auto& target = slots[(size_t) inst].layersOf (mic);
    target.clear();
    for (auto& L : layers)
    {
        LayerModel m;
        m.velLo = L.velLo;
        m.velHi = L.velHi;
        for (auto& s : L.samples) m.files.add (back[s.get()]);
        target.push_back (m);
    }
}

void KitManager::addFilesToLayer (int inst, int layer, const juce::Array<juce::File>& files, int mic)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    givePadANote (inst);
    auto& layers = slots[(size_t) inst].layersOf (mic);
    if (layer < 0 || layer >= (int) layers.size()) { addLayer (inst, files, mic); return; }
    for (auto& f : files) layers[(size_t) layer].files.addIfNotAlreadyThere (f);
}

void KitManager::addLayer (int inst, const juce::Array<juce::File>& files, int mic)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    givePadANote (inst);
    LayerModel m;
    m.files = files;
    slots[(size_t) inst].layersOf (mic).push_back (m);
    autoDistributeVelocities (inst, mic);
}

void KitManager::removeLayer (int inst, int layer, int mic)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    auto& layers = slots[(size_t) inst].layersOf (mic);
    if (layer >= 0 && layer < (int) layers.size())
        layers.erase (layers.begin() + layer);
}

void KitManager::removeFile (int inst, int layer, int fileIndex, int mic)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    auto& layers = slots[(size_t) inst].layersOf (mic);
    if (layer < 0 || layer >= (int) layers.size()) return;
    layers[(size_t) layer].files.remove (fileIndex);
    if (layers[(size_t) layer].files.isEmpty())
        layers.erase (layers.begin() + layer);
}

void KitManager::autoDistributeVelocities (int inst, int mic)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    auto& layers = slots[(size_t) inst].layersOf (mic);
    const auto n = layers.size();
    for (size_t i = 0; i < n; ++i)
    {
        layers[i].velLo = (float) i / (float) n;
        layers[i].velHi = (float) (i + 1) / (float) n;
    }
}

int KitManager::addMic (int inst, const juce::String& name)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (inst < 0 || inst >= kNumKitSlots) return -1;
    auto& s = slots[(size_t) inst];
    if ((int) s.mics.size() >= kMaxMics) return -1;
    MicModel m;
    m.name = name.trim().isNotEmpty() ? name.trim() : "Mic " + juce::String ((int) s.mics.size() + 2);
    s.mics.push_back (m);
    return (int) s.mics.size();
}

void KitManager::removeMic (int inst, int mic)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (inst < 0 || inst >= kNumKitSlots) return;
    auto& s = slots[(size_t) inst];
    if (mic >= 1 && mic <= (int) s.mics.size()) s.mics.erase (s.mics.begin() + (mic - 1));
}

void KitManager::renameMic (int inst, int mic, const juce::String& name)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (inst < 0 || inst >= kNumKitSlots) return;
    auto& s = slots[(size_t) inst];
    if (mic == 0) s.micName = name.trim();
    else if (mic >= 1 && mic <= (int) s.mics.size() && name.trim().isNotEmpty()) s.mics[(size_t) mic - 1].name = name.trim();
}

void KitManager::setExpanded (int inst, bool e)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (inst >= 0 && inst < kNumKitSlots) slots[(size_t) inst].expanded = e;
}

void KitManager::setMicMix (int inst, int mic, float volumeDb, float pan, bool mute)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (inst < 0 || inst >= kNumKitSlots) return;
    auto& s = slots[(size_t) inst];
    if (mic == kMainMicStrip)
    {
        s.mainVolumeDb = juce::jlimit (-100.0f, 12.0f, volumeDb);
        s.mainPan = juce::jlimit (-1.0f, 1.0f, pan);
        s.mainMute = mute;
        return;
    }
    if (mic < 1 || mic > (int) s.mics.size()) return;
    auto& m = s.mics[(size_t) mic - 1];
    m.volumeDb = juce::jlimit (-100.0f, 12.0f, volumeDb);
    m.pan = juce::jlimit (-1.0f, 1.0f, pan);
    m.mute = mute;
}

void KitManager::setMicOutput (int inst, int mic, int output)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (inst < 0 || inst >= kNumKitSlots) return;
    auto& s = slots[(size_t) inst];
    if (mic == kMainMicStrip) s.mainOutput = juce::jmax (-1, output);
    else if (mic >= 1 && mic <= (int) s.mics.size()) s.mics[(size_t) mic - 1].output = juce::jmax (-1, output);
}

namespace
{
    // Mic words in sample names, close mics first (the first one found in a group becomes the main mic).
    const char* const kMicWords[] = { "in", "inside", "close", "top", "near", "dry", "out", "outside", "bottom", "bot", "btm",
                                      "sub", "oh", "ohs", "overhead", "overheads", "room", "rooms", "amb", "ambience", "ambient",
                                      "far", "hall", "trash", "crush" };
    int micRank (const juce::String& word)
    {
        const auto w = word.toLowerCase();
        for (int i = 0; i < (int) std::size (kMicWords); ++i) if (w == kMicWords[i]) return i;
        return -1;
    }
}

juce::String KitManager::findMicName (const juce::String& fileName, juce::String* groupKey)
{
    // words of the name; the mic word is the last one that is a known mic name ("Kick In - Room" -> Room is
    // unusual; libraries put one mic word per name)
    juce::StringArray words;
    juce::String cur;
    for (auto c : fileName)
    {
        if (juce::CharacterFunctions::isLetterOrDigit (c)) cur << juce::String::charToString (c);
        else if (cur.isNotEmpty()) { words.add (cur); cur = {}; }
    }
    if (cur.isNotEmpty()) words.add (cur);
    int at = -1;
    for (int i = 0; i < words.size(); ++i) if (micRank (words[i]) >= 0) at = i;
    if (groupKey != nullptr)
    {
        juce::StringArray k;
        for (int i = 0; i < words.size(); ++i) k.add (i == at ? juce::String ("*") : words[i].toLowerCase());
        *groupKey = k.joinIntoString (" ");
    }
    if (at < 0) return {};
    auto w = words[at];
    const auto lw = w.toLowerCase();
    if (lw == "oh" || lw == "ohs") return lw.toUpperCase();
    return w.substring (0, 1).toUpperCase() + w.substring (1);
}

juce::Array<juce::File> KitManager::findMicSiblings (const juce::File& f)
{
    juce::String key;
    const auto mine = findMicName (f.getFileNameWithoutExtension(), &key);
    juce::Array<juce::File> out;
    out.add (f);
    if (mine.isEmpty()) return out;
    for (const auto& e : juce::RangedDirectoryIterator (f.getParentDirectory(), false, "*" + f.getFileExtension()))
    {
        const auto g = e.getFile();
        if (g == f) continue;
        juce::String k2;
        const auto mic = findMicName (g.getFileNameWithoutExtension(), &k2);
        if (mic.isNotEmpty() && k2 == key && ! mic.equalsIgnoreCase (mine)) out.add (g);
    }
    // main mic first (close mics before room), then by name
    std::stable_sort (out.begin(), out.end(), [] (const juce::File& a, const juce::File& b)
    {
        const int ra = micRank (findMicName (a.getFileNameWithoutExtension())), rb = micRank (findMicName (b.getFileNameWithoutExtension()));
        if (ra != rb) return ra < rb;
        return a.getFileName() < b.getFileName();
    });
    if (out.size() > kMaxMics + 1) out.removeRange (kMaxMics + 1, out.size());
    return out;
}

int KitManager::loadMicFiles (int inst, int mic, const juce::Array<juce::File>& files, juce::String& error)
{
    if (inst < 0 || inst >= kNumKitSlots || files.isEmpty()) { error = "Nothing to load."; return -1; }
    std::vector<LayerModel> layers;
    juce::Array<juce::File> audio;
    const auto& f0 = files.getFirst();
    if (isTciFile (f0))
    {
        if (! readTciLayers (f0, layers, error)) return -1;
    }
    else if (isTdeFile (f0))
    {
        SlotModel t;
        if (! readTdeSlot (f0, t, error)) return -1;
        layers = t.layers;
    }
    else
        for (auto& f : files) if (isAudioFile (f)) audio.add (f);
    if (layers.empty() && audio.isEmpty()) { error = "No samples in " + f0.getFileName(); return -1; }
    if (mic < 0)
    {
        auto name = findMicName (f0.getFileNameWithoutExtension());
        if (name.isEmpty()) name = audio.size() > 1 ? f0.getParentDirectory().getFileName() : f0.getFileNameWithoutExtension();
        mic = addMic (inst, name);
        if (mic < 0) { error = "This drum has " + juce::String (kMaxMics + 1) + " mics already."; return -1; }
    }
    if (! audio.isEmpty()) { assignFiles (inst, audio, mic); return mic; }
    {
        juce::Array<juce::File> fs;
        for (auto& L : layers) fs.addArray (L.files);
        loadInParallel (fs, 0.0);
    }
    std::lock_guard<std::recursive_mutex> l (mutex);
    givePadANote (inst);
    slots[(size_t) inst].layersOf (mic) = layers;
    return mic;
}

void KitManager::clearSlot (int inst)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (inst < 0 || inst >= kNumKitSlots) return;
    if (! isPadSlot (inst)) { slots[(size_t) inst].layers.clear(); slots[(size_t) inst].mics.clear(); slots[(size_t) inst].micName = {}; return; }
    for (int i = inst; i + 1 < kNumKitSlots; ++i) slots[(size_t) i] = slots[(size_t) (i + 1)];
    slots[(size_t) (kNumKitSlots - 1)] = {};
    slots[(size_t) (kNumKitSlots - 1)].midiNote = -1;
}

void KitManager::clearAll()
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    for (int i = 0; i < kNumKitSlots; ++i)
    {
        slots[(size_t) i].layers.clear();
        slots[(size_t) i].mics.clear();
        slots[(size_t) i].micName = {};
        if (isPadSlot (i)) { slots[(size_t) i].name = {}; slots[(size_t) i].midiNote = -1; }
        slots[(size_t) i].group = 0;
    }
    setDefaultGroups();   // a new kit starts with the default groups
}

int KitManager::importFolder (const juce::File& folder, juce::StringArray* unassigned)
{
    std::array<juce::Array<juce::File>, kNumInstruments> byInst;
    std::map<juce::String, juce::Array<juce::File>> others;   // sounds that are not one of the drums -> pads
    int count = 0;
    for (const auto& entry : juce::RangedDirectoryIterator (folder, true, "*.wav;*.wave;*.aif;*.aiff;*.flac"))
    {
        const auto f = entry.getFile();
        // try the file name first, then the parent folder names ("Snare/Top/03.wav")
        auto inst = guessInstrumentFromName (f.getFileNameWithoutExtension().toStdString());
        for (auto p = f.getParentDirectory(); inst == Instrument::Count && p != folder.getParentDirectory() && p.exists(); p = p.getParentDirectory())
        {
            inst = guessInstrumentFromName (p.getFileName().toStdString());
            if (p == folder) break;
        }
        if (inst == Instrument::Count)
        {
            // group by its own folder ("Cowbell/03.wav") or, loose in the kit folder, by name without numbers
            juce::String key = f.getParentDirectory() != folder ? f.getParentDirectory().getFileName()
                                                                 : f.getFileNameWithoutExtension();
            if (f.getParentDirectory() == folder)
            {
                auto words = juce::StringArray::fromTokens (key.replaceCharacters ("_-.", "   "), " ", "");
                juce::StringArray keep;
                for (auto w : words)
                {
                    const auto lw = w.toLowerCase();
                    const bool numberish = w.containsOnly ("0123456789") || (lw.startsWith ("v") && lw.substring (1).containsOnly ("0123456789"))
                                           || (lw.startsWith ("rr") && lw.substring (2).containsOnly ("0123456789"));
                    if (! numberish) keep.add (w.trimCharactersAtEnd ("0123456789"));
                }
                keep.removeEmptyStrings();
                key = keep.joinIntoString (" ");
            }
            if (key.isEmpty()) key = "Pad";
            others[key].add (f);
            ++count;
            continue;
        }
        byInst[(size_t) inst].add (f);
        ++count;
    }
    // Tom names are ambiguous ("tom" -> Tom 1); spread several distinct "Tom" files across toms only if
    // the files themselves carry numbers - otherwise keep them on Tom 1.
    if (getProgressPhase() != LoadPhase::None) setProgressTotal (count);
    for (int i = 0; i < kNumInstruments; ++i)
        if (! byInst[(size_t) i].isEmpty())
            assignFiles (i, byInst[(size_t) i]);
    // everything else goes onto free pads, named after its folder / file name
    for (auto& [key, files] : others)
    {
        int pad = -1;
        {
            std::lock_guard<std::recursive_mutex> l (mutex);
            for (int i = kNumInstruments; i < kNumKitSlots && pad < 0; ++i)
                if (slots[(size_t) i].isEmpty() && slots[(size_t) i].name.isEmpty()) pad = i;
            if (pad >= 0) slots[(size_t) pad].name = key;
        }
        if (pad < 0)
        {
            if (unassigned != nullptr) for (auto& f : files) unassigned->add (f.getFullPathName());
            count -= files.size();
            continue;
        }
        assignFiles (pad, files);
    }
    return count;
}

juce::var KitManager::toVar() const
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    auto* root = new juce::DynamicObject();
    root->setProperty ("format", "thruma-kit");
    root->setProperty ("version", 1);
    root->setProperty ("name", kitName);
    juce::Array<juce::var> insts;
    for (int i = 0; i < kNumKitSlots; ++i)
    {
        const auto& s = slots[(size_t) i];
        if (isPadSlot (i) && s.isEmpty() && s.name.isEmpty()) continue;
        auto* o = new juce::DynamicObject();
        if (isPadSlot (i))
        {
            o->setProperty ("pad", i - kNumInstruments + 1);
            o->setProperty ("name", s.name);
        }
        else
            o->setProperty ("instrument", getInstrumentName ((Instrument) i));
        o->setProperty ("midiNote", s.midiNote);
        o->setProperty ("volumeDb", s.volumeDb);
        o->setProperty ("pan", s.pan);
        if (s.mute) o->setProperty ("mute", true);
        if (s.solo) o->setProperty ("solo", true);
        if (s.output > 0) o->setProperty ("output", s.output);
        if (s.group > 0) o->setProperty ("group", s.group);
        if (s.expanded) o->setProperty ("expanded", true);
        if (s.mainVolumeDb != 0.0f || s.mainPan != 0.0f || s.mainMute || s.mainOutput >= 0 || s.mainGroup > 0)
        {
            auto* mm = new juce::DynamicObject();
            mm->setProperty ("volumeDb", s.mainVolumeDb);
            mm->setProperty ("pan", s.mainPan);
            if (s.mainMute) mm->setProperty ("mute", true);
            if (s.mainOutput >= 0) mm->setProperty ("output", s.mainOutput);
            if (s.mainGroup > 0) mm->setProperty ("group", s.mainGroup);
            o->setProperty ("mainMic", juce::var (mm));
        }
        o->setProperty ("roundRobin", s.rrMode == RoundRobinMode::Cycle ? "cycle" : "random");
        auto layersVar = [] (const std::vector<LayerModel>& ls)
        {
            juce::Array<juce::var> layers;
            for (auto& L : ls)
            {
                auto* lo = new juce::DynamicObject();
                lo->setProperty ("velLo", L.velLo);
                lo->setProperty ("velHi", L.velHi);
                juce::Array<juce::var> files;
                for (auto& f : L.files) files.add (f.getFullPathName());
                lo->setProperty ("files", files);
                layers.add (juce::var (lo));
            }
            return layers;
        };
        o->setProperty ("layers", layersVar (s.layers));
        if (s.micName.isNotEmpty()) o->setProperty ("micName", s.micName);
        if (! s.mics.empty())
        {
            juce::Array<juce::var> mics;
            for (auto& m : s.mics)
            {
                auto* mo = new juce::DynamicObject();
                mo->setProperty ("name", m.name);
                mo->setProperty ("volumeDb", m.volumeDb);
                mo->setProperty ("pan", m.pan);
                if (m.mute) mo->setProperty ("mute", true);
                if (m.output >= 0) mo->setProperty ("output", m.output);
                if (m.group > 0) mo->setProperty ("group", m.group);
                mo->setProperty ("layers", layersVar (m.layers));
                mics.add (juce::var (mo));
            }
            o->setProperty ("mics", mics);
        }
        insts.add (juce::var (o));
    }
    root->setProperty ("instruments", insts);
    juce::Array<juce::var> gs;
    for (auto& g : groups)
    {
        auto* go = new juce::DynamicObject();
        go->setProperty ("id", g.id);
        go->setProperty ("name", g.name);
        go->setProperty ("colour", juce::String::toHexString ((int) g.colour));
        go->setProperty ("on", g.on);
        gs.add (juce::var (go));
    }
    root->setProperty ("groups", gs);   // written even when empty: no groups stays no groups
    return juce::var (root);
}

void KitManager::fromVar (const juce::var& v)
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    if (! v.isObject()) return;
    for (int i = 0; i < kNumKitSlots; ++i)
    {
        slots[(size_t) i] = {};
        slots[(size_t) i].midiNote = i < kNumInstruments ? getProfile ((Instrument) i).defaultMidiNote : -1;
    }
    kitName = v.getProperty ("name", "Untitled Kit").toString();
    if (auto* insts = v.getProperty ("instruments", {}).getArray())
    {
        for (auto& iv : *insts)
        {
            const auto name = iv.getProperty ("instrument", "").toString();
            int idx = -1;
            for (int i = 0; i < kNumInstruments; ++i)
                if (name == getInstrumentName ((Instrument) i)) idx = i;
            if (const int pad = (int) iv.getProperty ("pad", 0); pad >= 1 && pad <= kNumPads)
            {
                idx = kNumInstruments + pad - 1;
                slots[(size_t) idx].name = iv.getProperty ("name", "").toString();
            }
            if (idx < 0) continue;
            auto& s = slots[(size_t) idx];
            s.midiNote = juce::jlimit (0, 127, (int) iv.getProperty ("midiNote", s.midiNote));
            s.volumeDb = juce::jlimit (-100.0f, 12.0f, (float) (double) iv.getProperty ("volumeDb", 0.0));
            s.pan = juce::jlimit (-1.0f, 1.0f, (float) (double) iv.getProperty ("pan", 0.0));
            s.mute = (bool) iv.getProperty ("mute", false);
            s.solo = (bool) iv.getProperty ("solo", false);
            s.output = juce::jmax (0, (int) iv.getProperty ("output", 0));
            s.group = juce::jmax (0, (int) iv.getProperty ("group", 0));
            s.expanded = (bool) iv.getProperty ("expanded", false);
            if (const auto mm = iv.getProperty ("mainMic", {}); mm.isObject())
            {
                s.mainVolumeDb = juce::jlimit (-100.0f, 12.0f, (float) (double) mm.getProperty ("volumeDb", 0.0));
                s.mainPan = juce::jlimit (-1.0f, 1.0f, (float) (double) mm.getProperty ("pan", 0.0));
                s.mainMute = (bool) mm.getProperty ("mute", false);
                s.mainOutput = juce::jmax (-1, (int) mm.getProperty ("output", -1));
                s.mainGroup = juce::jmax (0, (int) mm.getProperty ("group", 0));
            }
            s.rrMode = iv.getProperty ("roundRobin", "cycle").toString() == "random" ? RoundRobinMode::Random : RoundRobinMode::Cycle;
            auto readLayers = [] (const juce::var& lsv)
            {
                std::vector<LayerModel> out;
                if (auto* layers = lsv.getArray())
                    for (auto& lv : *layers)
                    {
                        LayerModel m;
                        m.velLo = (float) (double) lv.getProperty ("velLo", 0.0);
                        m.velHi = (float) (double) lv.getProperty ("velHi", 1.0);
                        if (auto* files = lv.getProperty ("files", {}).getArray())
                            for (auto& fv : *files) m.files.add (juce::File (fv.toString()));
                        out.push_back (m);
                    }
                return out;
            };
            s.layers = readLayers (iv.getProperty ("layers", {}));
            s.micName = iv.getProperty ("micName", "").toString();
            if (auto* mics = iv.getProperty ("mics", {}).getArray())
                for (auto& mv : *mics)
                {
                    if ((int) s.mics.size() >= kMaxMics) break;
                    MicModel m;
                    m.name = mv.getProperty ("name", "Mic").toString();
                    m.volumeDb = juce::jlimit (-100.0f, 12.0f, (float) (double) mv.getProperty ("volumeDb", 0.0));
                    m.pan = juce::jlimit (-1.0f, 1.0f, (float) (double) mv.getProperty ("pan", 0.0));
                    m.mute = (bool) mv.getProperty ("mute", false);
                    m.output = juce::jmax (-1, (int) mv.getProperty ("output", -1));
                    m.group = juce::jmax (0, (int) mv.getProperty ("group", 0));
                    m.layers = readLayers (mv.getProperty ("layers", {}));
                    s.mics.push_back (m);
                }
        }
    }

    // mixer groups (projects saved before groups existed get the default ones)
    if (auto* gs = v.getProperty ("groups", {}).getArray())
    {
        groups.clear();
        nextGroupId = 1;
        for (auto& gv : *gs)
        {
            if ((int) groups.size() >= kMaxGroups) break;
            MixGroup g;
            g.id = (int) gv.getProperty ("id", 0);
            if (g.id <= 0) continue;
            g.name = gv.getProperty ("name", "Group").toString();
            g.colour = (juce::uint32) gv.getProperty ("colour", "ff4fa3e0").toString().getHexValue32();
            g.on = (bool) gv.getProperty ("on", true);
            groups.push_back (g);
            nextGroupId = juce::jmax (nextGroupId, g.id + 1);
        }
        auto known = [this] (int id) { for (auto& g : groups) if (g.id == id) return true; return false; };
        for (auto& s : slots)
        {
            if (! known (s.group)) s.group = 0;
            if (! known (s.mainGroup)) s.mainGroup = 0;
            for (auto& m : s.mics) if (! known (m.group)) m.group = 0;
        }
    }
    else
        setDefaultGroups();
}

namespace
{
    // Lossless FLAC copy of a sample, for TDE files. Returns false (store the original data)
    // when FLAC can't hold the data bit-exactly (float or 32-bit samples) or isn't smaller.
    bool encodeFlac (std::unique_ptr<juce::AudioFormatReader> reader, juce::int64 originalSize, juce::MemoryBlock& out)
    {
        if (reader == nullptr || reader->usesFloatingPointData || reader->lengthInSamples <= 0) return false;
        const int bits = (int) reader->bitsPerSample;
        if (bits != 16 && bits != 24) return false;
        if (reader->numChannels < 1 || reader->numChannels > 8) return false;

        juce::FlacAudioFormat flac;
        std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::MemoryOutputStream> (out, false);
        auto writer = flac.createWriterFor (stream, juce::AudioFormatWriterOptions{}
                                                       .withSampleRate (reader->sampleRate)
                                                       .withNumChannels ((int) reader->numChannels)
                                                       .withBitsPerSample (bits)
                                                       .withQualityOptionIndex (5));
        if (writer == nullptr) return false;
        const bool ok = writer->writeFromAudioReader (*reader, 0, -1);
        writer.reset();   // flushes into 'out'
        return ok && out.getSize() > 0 && (juce::int64) out.getSize() < originalSize;
    }
}

juce::File KitManager::getTdeLibraryFolder()
{
    return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Thruma").getChildFile ("TDE");
}

bool KitManager::saveSlotTde (int slot, const juce::File& dest, juce::String& error)
{
    const auto m = getSlot (slot);
    if (m.isEmpty()) { error = "This drum has no samples to save."; return false; }
    return saveModelTde (m, slot < kNumInstruments ? juce::String (getInstrumentName ((Instrument) slot)) : juce::String ("Pad"),
                         isPadSlot (slot) ? getSlotName (slot) : dest.getFileNameWithoutExtension(), dest, error);
}

bool KitManager::saveModelTde (const SlotModel& m, const juce::String& drum, const juce::String& name, const juce::File& dest, juce::String& error)
{
    if (m.isEmpty()) { error = "There are no samples to save."; return false; }
    juce::ZipFile::Builder zip;
    auto* root = new juce::DynamicObject();
    root->setProperty ("format", "thruma-tde");
    root->setProperty ("version", 2);   // 2: samples may be FLAC (lossless); 1 = WAV only
    root->setProperty ("name", name);
    root->setProperty ("drum", drum);
    root->setProperty ("roundRobin", m.rrMode == RoundRobinMode::Random ? "random" : "cycle");
    int n = 0;
    auto writeLayers = [&] (const std::vector<LayerModel>& src, juce::Array<juce::var>& layers) -> bool
    {
    for (size_t l = 0; l < src.size(); ++l)
    {
        auto* lo = new juce::DynamicObject();
        lo->setProperty ("velLo", src[l].velLo);
        lo->setProperty ("velHi", src[l].velHi);
        juce::Array<juce::var> files;
        for (auto& f : src[l].files)
        {
            if (! sampleExists (f)) { error = "Missing sample: " + f.getFullPathName(); return false; }
            const auto prefix = "samples/" + juce::String (++n).paddedLeft ('0', 3) + "_";
            const auto container = containerOf (f);
            if (container.hasFileExtension ("tde"))
            {
                // already stored in a TDE (FLAC or WAV): copied as it is
                juce::ZipFile src (container);
                const int idx = src.getIndexOfFileName (entryName (f, container));
                std::unique_ptr<juce::InputStream> in (idx >= 0 ? src.createStreamForEntry (idx) : nullptr);
                if (in == nullptr) { error = "Could not read " + f.getFullPathName(); return false; }
                juce::MemoryBlock raw;
                in->readIntoMemoryBlock (raw);
                const auto stored = prefix + f.getFileName();
                zip.addEntry (new juce::MemoryInputStream (std::move (raw)), 0, stored, container.getLastModificationTime());
                files.add (stored);
                continue;
            }
            juce::MemoryBlock flacData;
            const auto size = container != juce::File() ? std::numeric_limits<juce::int64>::max() : f.getSize();
            if (encodeFlac (createReader (f), size, flacData))
            {
                // Lossless: decodes to exactly the same samples as the original, about half the size.
                const auto stored = prefix + f.getFileNameWithoutExtension() + ".flac";
                zip.addEntry (new juce::MemoryInputStream (std::move (flacData)), 0, stored, sampleTime (f));
                files.add (stored);
            }
            else if (container == juce::File())
            {
                const auto stored = prefix + f.getFileName();
                zip.addFile (f, 6, stored);   // the original file, unchanged
                files.add (stored);
            }
            else
            {
                // a TCI sample past full scale: stored as 32-bit float WAV
                juce::MemoryBlock wavData;
                auto reader = createReader (f);
                if (reader == nullptr) { error = "Could not read " + f.getFullPathName(); return false; }
                juce::AudioBuffer<float> buf ((int) reader->numChannels, (int) reader->lengthInSamples);
                reader->read (&buf, 0, buf.getNumSamples(), 0, true, true);
                {
                    juce::WavAudioFormat wav;
                    std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::MemoryOutputStream> (wavData, false);
                    auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (reader->sampleRate)
                                                         .withNumChannels ((int) reader->numChannels).withBitsPerSample (32)
                                                         .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
                    if (w == nullptr || ! w->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples())) { error = "Could not encode " + f.getFileName(); return false; }
                }
                const auto stored = prefix + f.getFileNameWithoutExtension() + ".wav";
                zip.addEntry (new juce::MemoryInputStream (std::move (wavData)), 0, stored, sampleTime (f));
                files.add (stored);
            }
        }
        lo->setProperty ("files", files);
        layers.add (juce::var (lo));
    }
    return true;
    };
    juce::Array<juce::var> layers;
    if (! writeLayers (m.layers, layers)) return false;
    root->setProperty ("layers", layers);
    if (m.micName.isNotEmpty()) root->setProperty ("micName", m.micName);
    if (! m.mics.empty())
    {
        juce::Array<juce::var> mics;
        for (auto& mic : m.mics)
        {
            juce::Array<juce::var> ml;
            if (! writeLayers (mic.layers, ml)) return false;
            auto* mo = new juce::DynamicObject();
            mo->setProperty ("name", mic.name);
            mo->setProperty ("volumeDb", mic.volumeDb);
            mo->setProperty ("pan", mic.pan);
            if (mic.mute) mo->setProperty ("mute", true);
            mo->setProperty ("layers", ml);
            mics.add (juce::var (mo));
        }
        root->setProperty ("mics", mics);
        root->setProperty ("mainVolumeDb", m.mainVolumeDb);
        root->setProperty ("mainPan", m.mainPan);
        if (m.mainMute) root->setProperty ("mainMute", true);
    }
    const auto json = juce::JSON::toString (juce::var (root), false);
    zip.addEntry (new juce::MemoryInputStream (json.toRawUTF8(), json.getNumBytesAsUTF8(), true), 6, "thruma-tde.json", juce::Time::getCurrentTime());

    auto out = dest.withFileExtension ("tde");
    juce::TemporaryFile tmp (out);
    {
        juce::FileOutputStream os (tmp.getFile());
        if (! os.openedOk() || ! zip.writeToStream (os, nullptr)) { error = "Could not write " + out.getFileName(); return false; }
    }
    if (! tmp.overwriteTargetFileWithTemporary()) { error = "Could not write " + out.getFileName(); return false; }
    return true;
}

namespace
{
    bool readTdeHeader (juce::ZipFile& zip, juce::String& json, juce::var& v)
    {
        const int idx = zip.getIndexOfFileName ("thruma-tde.json");
        if (idx < 0) return false;
        if (std::unique_ptr<juce::InputStream> in { zip.createStreamForEntry (idx) }) json = in->readEntireStreamAsString();
        v = juce::JSON::parse (json);
        return v.getProperty ("format", "").toString() == "thruma-tde";
    }

    int countTdeSamples (const juce::var& v)
    {
        int n = 0;
        auto count = [&n] (const juce::var& lsv)
        {
            if (auto* ls = lsv.getArray())
                for (auto& lv : *ls)
                    if (auto* fs = lv.getProperty ("files", {}).getArray()) n += fs->size();
        };
        count (v.getProperty ("layers", {}));
        if (auto* mics = v.getProperty ("mics", {}).getArray())
            for (auto& mv : *mics) count (mv.getProperty ("layers", {}));
        return n;
    }
}

int KitManager::saveAllTde (const juce::File& folder, juce::StringArray& errors)
{
    if (! folder.createDirectory()) { errors.add ("Could not create " + folder.getFullPathName()); return 0; }
    const auto kit = getKitName().trim();
    juce::StringArray usedNames;
    int saved = 0;
    for (int slot = 0; slot < kNumKitSlots; ++slot)
    {
        if (getSlot (slot).isEmpty()) continue;
        auto base = juce::File::createLegalFileName ((kit.isNotEmpty() ? kit + " - " : juce::String()) + getSlotName (slot));
        auto name = base;
        for (int k = 2; usedNames.contains (name, true); ++k) name = base + " " + juce::String (k);
        usedNames.add (name);
        juce::String err;
        if (saveSlotTde (slot, folder.getChildFile (name + ".tde"), err)) ++saved;
        else errors.add (getSlotName (slot) + ": " + err);
    }
    if (saved == 0 && errors.isEmpty()) errors.add ("The kit has no samples to save.");
    return saved;
}

int KitManager::loadTdeFiles (const juce::Array<juce::File>& files, juce::StringArray& errors)
{
    struct Item { juce::File file; int slot = -1; };
    std::vector<Item> items;
    std::array<bool, kNumKitSlots> taken {};
    int total = 0;
    int nextPad = kNumInstruments + getNumUsedPads();
    juce::Array<juce::File> asMics;   // loaded with another file of the same drum
    for (auto& f : files)
    {
        if (asMics.contains (f)) continue;
        if (auto sib = findMicSiblings (f); sib.size() > 1)
        {
            for (auto& g : sib) if (g != f) asMics.add (g);
        }
        juce::String drum;
        int count = 0;
        if (isTciFile (f))
        {
            // no drum stored in a TCI: go by its name ("Kick 1 - Mixed.tci" -> Kick)
            juce::MemoryBlock head;
            juce::FileInputStream in (f);
            if (in.openedOk()) in.readIntoMemoryBlock (head, 1024);
            count = thruma::peekTciSampleCount ((const uint8_t*) head.getData(), head.getSize());
            if (count < 0) { errors.add (f.getFileName() + " is not a Trigger (.tci) file."); continue; }
            const auto guess = thruma::guessInstrumentFromName (f.getFileNameWithoutExtension().toStdString());
            if (guess != thruma::Instrument::Count) drum = getInstrumentName (guess);
        }
        else
        {
            juce::ZipFile zip (f);
            juce::String json; juce::var v;
            if (! readTdeHeader (zip, json, v)) { errors.add (f.getFileName() + " is not a TDE file."); continue; }
            drum = v.getProperty ("drum", "").toString();
            count = countTdeSamples (v);
        }
        int slot = -1;
        for (int i = 0; i < kNumInstruments; ++i)
            if (drum.equalsIgnoreCase (getInstrumentName ((Instrument) i)) && ! taken[(size_t) i]) slot = i;
        if (slot < 0)
        {
            if (nextPad >= kNumKitSlots) { errors.add (f.getFileName() + ": no free pads left."); continue; }
            slot = nextPad++;
        }
        taken[(size_t) slot] = true;
        total += count;
        items.push_back ({ f, slot });
    }
    if (getProgressPhase() != LoadPhase::None) setProgressTotal (total);
    int loaded = 0;
    for (auto& it : items)
    {
        juce::String err;
        if (loadSlotTde (it.slot, it.file, err, false)) ++loaded;
        else errors.add (err);
    }
    return loaded;
}

bool KitManager::readTdeSlot (const juce::File& tde, SlotModel& out, juce::String& error)
{
    juce::ZipFile zip (tde);
    juce::String json; juce::var v;
    if (! readTdeHeader (zip, json, v)) { error = tde.getFileName() + " is not a TDE file."; return false; }

    // samples are read straight from the TDE when the kit loads ("<file.tde>/samples/001_x.flac")
    auto readLayers = [&tde, &zip] (const juce::var& lsv)
    {
        std::vector<LayerModel> layers;
        if (auto* ls = lsv.getArray())
            for (auto& lv : *ls)
            {
                LayerModel lm;
                lm.velLo = (float) (double) lv.getProperty ("velLo", 0.0);
                lm.velHi = (float) (double) lv.getProperty ("velHi", 1.0);
                if (auto* fs = lv.getProperty ("files", {}).getArray())
                    for (auto& fv : *fs)
                        if (zip.getIndexOfFileName (fv.toString()) >= 0) lm.files.add (tde.getChildFile (fv.toString()));
                if (! lm.files.isEmpty()) layers.push_back (lm);
            }
        return layers;
    };
    out = {};
    out.layers = readLayers (v.getProperty ("layers", {}));
    out.micName = v.getProperty ("micName", "").toString();
    if (auto* mics = v.getProperty ("mics", {}).getArray())
        for (auto& mv : *mics)
        {
            if ((int) out.mics.size() >= kMaxMics) break;
            MicModel m;
            m.name = mv.getProperty ("name", "Mic").toString();
            m.volumeDb = juce::jlimit (-100.0f, 12.0f, (float) (double) mv.getProperty ("volumeDb", 0.0));
            m.pan = juce::jlimit (-1.0f, 1.0f, (float) (double) mv.getProperty ("pan", 0.0));
            m.mute = (bool) mv.getProperty ("mute", false);
            m.layers = readLayers (mv.getProperty ("layers", {}));
            out.mics.push_back (m);
        }
    out.mainVolumeDb = juce::jlimit (-100.0f, 12.0f, (float) (double) v.getProperty ("mainVolumeDb", 0.0));
    out.mainPan = juce::jlimit (-1.0f, 1.0f, (float) (double) v.getProperty ("mainPan", 0.0));
    out.mainMute = (bool) v.getProperty ("mainMute", false);
    out.rrMode = v.getProperty ("roundRobin", "cycle").toString() == "random" ? RoundRobinMode::Random : RoundRobinMode::Cycle;
    out.name = v.getProperty ("name", tde.getFileNameWithoutExtension()).toString();
    if (out.layers.empty()) { error = tde.getFileName() + " has no samples."; return false; }
    return true;
}

bool KitManager::loadSlotFiles (int slot, const juce::Array<juce::File>& filesIn, juce::String& error, bool setProgress)
{
    juce::Array<juce::File> files;
    for (auto& f : filesIn) if (isDrumFile (f)) files.addIfNotAlreadyThere (f);
    if (files.isEmpty()) { error = "No .tde or .tci files to load."; return false; }
    if (files.size() == 1) return loadSlotTde (slot, files[0], error, setProgress);

    // close mics first; files without a mic word keep the order they were picked in, after the named close mics
    std::stable_sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b)
    {
        auto rank = [] (const juce::File& f) { const int r = micRank (findMicName (f.getFileNameWithoutExtension())); return r < 0 ? 1000 : r; };
        return rank (a) < rank (b);
    });
    // a file with no mic word goes first only if no file names a mic
    if (findMicName (files.getFirst().getFileNameWithoutExtension()).isEmpty())
        for (int i = 1; i < files.size(); ++i)
            if (findMicName (files[i].getFileNameWithoutExtension()).isNotEmpty()) { files.move (i, 0); break; }

    if (setProgress && getProgressPhase() != LoadPhase::None)
    {
        int total = 0;
        for (auto& f : files)
        {
            if (isTciFile (f))
            {
                juce::MemoryBlock head;
                juce::FileInputStream in (f);
                if (in.openedOk()) in.readIntoMemoryBlock (head, 1024);
                total += juce::jmax (1, thruma::peekTciSampleCount ((const uint8_t*) head.getData(), head.getSize()));
            }
            else
            {
                juce::ZipFile zip (f);
                juce::String json; juce::var v;
                if (readTdeHeader (zip, json, v)) total += countTdeSamples (v);
            }
        }
        setProgressTotal (total);
    }

    SlotModel t;
    bool haveMain = false;
    juce::StringArray problems;
    int leftOut = 0;
    auto uniqueName = [&t] (juce::String n)
    {
        auto taken = [&t] (const juce::String& x)
        {
            if (t.getMicName (0).equalsIgnoreCase (x)) return true;
            for (auto& m : t.mics) if (m.name.equalsIgnoreCase (x)) return true;
            return false;
        };
        if (! taken (n)) return n;
        for (int k = 2;; ++k) if (! taken (n + " " + juce::String (k))) return n + " " + juce::String (k);
    };
    for (auto& f : files)
    {
        SlotModel one;
        juce::String e;
        if (isTciFile (f))
        {
            if (! readTciLayers (f, one.layers, e)) { problems.add (e); continue; }
            // (its samples are decoded with the others below)
        }
        else if (! readTdeSlot (f, one, e)) { problems.add (e); continue; }
        const auto word = findMicName (f.getFileNameWithoutExtension());
        // a mic is named by the mic word in its file name, or else after the file ("Kick 9.tde" -> "Kick 9")
        const auto name = word.isNotEmpty() ? word : f.getFileNameWithoutExtension();
        if (! haveMain)
        {
            t.layers = one.layers;
            t.rrMode = one.rrMode;
            t.micName = word.isNotEmpty() ? word : one.micName;   // the main mic: its word, or the TDE's own name for it
            t.name = one.name.isNotEmpty() ? one.name : f.getFileNameWithoutExtension();
            haveMain = true;
        }
        else
        {
            if ((int) t.mics.size() >= kMaxMics) { ++leftOut; continue; }
            MicModel m;
            m.name = uniqueName (name);
            m.layers = one.layers;
            t.mics.push_back (m);
        }
        for (auto& om : one.mics)   // a TDE's own mics come along
        {
            if ((int) t.mics.size() >= kMaxMics) { ++leftOut; continue; }
            auto m = om;
            m.name = uniqueName (om.name);
            t.mics.push_back (m);
        }
    }
    releaseTciCache();
    if (! haveMain) { error = problems.isEmpty() ? "Nothing could be loaded." : problems[0]; return false; }
    juce::Array<juce::File> all;
    for (auto& L : t.layers) all.addArray (L.files);
    for (auto& m : t.mics) for (auto& L : m.layers) all.addArray (L.files);
    loadInParallel (all, 0.0);

    if (leftOut > 0) problems.add (juce::String (leftOut) + " left out: a drum has at most " + juce::String (kMaxMics + 1) + " mics");
    error = problems.joinIntoString ("; ");

    std::lock_guard<std::recursive_mutex> l (mutex);
    givePadANote (slot);
    auto& s = slots[(size_t) slot];
    s.layers = t.layers;
    s.micName = t.micName;
    for (auto& m : t.mics)
        for (auto& old : s.mics)
            if (old.name == m.name) { m.output = old.output; m.volumeDb = old.volumeDb; m.pan = old.pan; m.mute = old.mute; }
    s.mics = t.mics;
    s.rrMode = t.rrMode;
    if (isPadSlot (slot) && s.name.isEmpty()) s.name = t.name;
    return true;
}

bool KitManager::loadSlotTde (int slot, const juce::File& tde, juce::String& error, bool setProgress, bool withMics)
{
    if (isTciFile (tde)) return loadSlotTci (slot, tde, error, setProgress, withMics);

    SlotModel t;
    if (! readTdeSlot (tde, t, error)) return false;
    // a TDE without mics of its own, saved one per mic ("Kick - In.tde", "Kick - Room.tde"): the others become its mics
    juce::Array<juce::File> siblings;
    if (withMics && t.mics.empty())
    {
        siblings = findMicSiblings (tde);
        if (siblings.size() > 1 && siblings.getFirst() != tde)
        {
            SlotModel main;
            if (readTdeSlot (siblings.getFirst(), main, error)) { t.layers = main.layers; t.rrMode = main.rrMode; }
        }
        if (siblings.size() > 1) t.micName = findMicName (siblings.getFirst().getFileNameWithoutExtension());
        for (int i = 1; i < siblings.size(); ++i)
        {
            SlotModel o;
            juce::String e;
            if (! readTdeSlot (siblings[i], o, e)) continue;
            MicModel m;
            m.name = findMicName (siblings[i].getFileNameWithoutExtension());
            m.layers = o.layers;
            t.mics.push_back (m);
        }
    }
    juce::Array<juce::File> all;
    for (auto& L : t.layers) all.addArray (L.files);
    for (auto& m : t.mics) for (auto& L : m.layers) all.addArray (L.files);
    if (setProgress && getProgressPhase() != LoadPhase::None) setProgressTotal (all.size());
    loadInParallel (all, 0.0);   // decode now (counts on the loading bar), outside the lock

    std::lock_guard<std::recursive_mutex> l (mutex);
    givePadANote (slot);
    auto& s = slots[(size_t) slot];
    s.layers = t.layers;   // exactly the saved velocity ranges
    s.micName = t.micName;
    // the drum's mixer settings stay; its mics come from the file (keeping a mic's output if it has the same name)
    std::vector<MicModel> mics = t.mics;
    for (auto& m : mics)
        for (auto& old : s.mics)
            if (old.name == m.name) m.output = old.output;
    s.mics = mics;
    if (! t.mics.empty()) { s.mainVolumeDb = t.mainVolumeDb; s.mainPan = t.mainPan; s.mainMute = t.mainMute; }   // the mic balance saved in the TDE
    s.rrMode = t.rrMode;
    if (isPadSlot (slot) && s.name.isEmpty()) s.name = t.name;
    return true;
}

struct KitManager::TciCache
{
    juce::String path;
    juce::Time mtime;
    juce::int64 size = 0;
    thruma::TciInstrument inst;           // layout only (samples not decoded)
    std::map<juce::String, int> byName;   // "<name>.wav" -> sample index
    std::vector<LayerModel> layers;
};

namespace
{
    // One TCI sample as WAV data: 24-bit when it fits (bit-exact), else 32-bit float (some TCIs go past full scale).
    bool writeTciWav (const thruma::TciSample& s, double rate, std::unique_ptr<juce::OutputStream> os)
    {
        int32_t peak = 0;
        for (auto& c : s.data) for (auto v : c) peak = std::max (peak, v < 0 ? -v : v);
        const bool asFloat = peak > (1 << 23) - 1;
        const int n = s.frames(), nch = s.channels;
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}
                                                   .withSampleRate (rate)
                                                   .withNumChannels (nch)
                                                   .withBitsPerSample (asFloat ? 32 : 24)
                                                   .withSampleFormat (asFloat ? juce::AudioFormatWriterOptions::SampleFormat::floatingPoint
                                                                              : juce::AudioFormatWriterOptions::SampleFormat::automatic));
        if (writer == nullptr) return false;
        if (asFloat)
        {
            juce::AudioBuffer<float> buf (nch, n);
            for (int c = 0; c < nch; ++c)
                for (int i = 0; i < n; ++i) buf.setSample (c, i, (float) s.data[(size_t) c][(size_t) i] / 8388608.0f);
            return writer->writeFromAudioSampleBuffer (buf, 0, n);
        }
        // integer writers take left-justified 32-bit samples
        std::vector<std::vector<int>> shifted ((size_t) nch, std::vector<int> ((size_t) n));
        std::vector<const int*> ptrs ((size_t) nch + 1, nullptr);
        for (int c = 0; c < nch; ++c)
        {
            for (int i = 0; i < n; ++i) shifted[(size_t) c][(size_t) i] = (int) ((uint32_t) s.data[(size_t) c][(size_t) i] << 8);
            ptrs[(size_t) c] = shifted[(size_t) c].data();
        }
        return writer->write (ptrs.data(), n);
    }
}

juce::File KitManager::containerOf (const juce::File& f)
{
    auto p = f.getParentDirectory();
    for (int depth = 0; depth < 4 && p != p.getParentDirectory(); ++depth, p = p.getParentDirectory())
        if (p.hasFileExtension ("tde;tci") && p.existsAsFile()) return p;
    return {};
}

bool KitManager::sampleExists (const juce::File& f)
{
    return f.existsAsFile() || containerOf (f) != juce::File();
}

juce::Time KitManager::sampleTime (const juce::File& f)
{
    const auto c = containerOf (f);
    return c != juce::File() ? c.getLastModificationTime() : f.getLastModificationTime();
}

std::shared_ptr<KitManager::TciCache> KitManager::getTci (const juce::File& tci, juce::String& error)
{
    const auto key = tci.getFullPathName();
    {
        std::lock_guard<std::mutex> l (tciMutex);
        if (auto it = tciIndex.find (key); it != tciIndex.end()
            && it->second->mtime == tci.getLastModificationTime() && it->second->size == tci.getSize())
            return it->second;
    }
    // read the layout (no decoding: a sample is decoded when it is loaded), outside the lock
    juce::MemoryBlock data;
    if (! tci.loadFileAsData (data)) { error = "Could not read " + tci.getFileName(); return nullptr; }
    auto c = std::make_shared<TciCache>();
    std::string e;
    if (! thruma::readTci ((const uint8_t*) data.getData(), data.getSize(), c->inst, e, false)) { error = tci.getFileName() + ": " + juce::String (e); return nullptr; }
    c->path = key;
    c->mtime = tci.getLastModificationTime();
    c->size = tci.getSize();
    const auto base = juce::File::createLegalFileName (tci.getFileNameWithoutExtension());
    const auto& art = c->inst.articulations.front();
    const int nl = (int) art.layers.size();
    for (int li = 0; li < nl; ++li)
    {
        const auto& L = art.layers[(size_t) li];
        LayerModel lm;
        // TCI layers start at a MIDI velocity; each runs up to where the next one starts
        lm.velLo = li == 0 ? 0.0f : ((float) L.velLo - 0.5f) / 127.0f;
        lm.velHi = li == nl - 1 ? 1.0f : ((float) art.layers[(size_t) li + 1].velLo - 0.5f) / 127.0f;
        for (size_t r = 0; r < L.samples.size(); ++r)
        {
            const auto name = base + "_v" + juce::String (li + 1).paddedLeft ('0', 2) + "_rr" + juce::String ((int) r + 1).paddedLeft ('0', 2) + ".wav";
            c->byName[name] = L.samples[r];
            lm.files.add (tci.getChildFile (name));
        }
        c->layers.push_back (lm);
    }
    std::lock_guard<std::mutex> l (tciMutex);
    tciIndex[key] = c;
    return c;
}

std::unique_ptr<juce::AudioFormatReader> KitManager::createReader (const juce::File& f)
{
    const auto c = containerOf (f);
    if (c == juce::File()) return std::unique_ptr<juce::AudioFormatReader> (formats.createReaderFor (f));
    juce::MemoryBlock data;
    if (c.hasFileExtension ("tde"))
    {
        juce::ZipFile zip (c);
        const int idx = zip.getIndexOfFileName (entryName (f, c));
        if (idx < 0) return nullptr;
        std::unique_ptr<juce::InputStream> in (zip.createStreamForEntry (idx));
        if (in == nullptr) return nullptr;
        in->readIntoMemoryBlock (data);
    }
    else
    {
        juce::String err;
        auto t = getTci (c, err);
        if (t == nullptr) return nullptr;
        const auto it = t->byName.find (f.getFileName());
        if (it == t->byName.end() || it->second < 0 || it->second >= t->inst.numSamples()) return nullptr;
        // read and decode just this sample
        const auto [offset, size] = t->inst.sampleBlobs[(size_t) it->second];
        juce::FileInputStream in (c);
        juce::MemoryBlock blob (size);
        if (! in.openedOk() || ! in.setPosition ((juce::int64) offset) || in.read (blob.getData(), (int) size) != (int) size) return nullptr;
        thruma::TciSample sample;
        if (! thruma::decodeTciSample ((const uint8_t*) blob.getData(), size, sample)) return nullptr;
        if (! writeTciWav (sample, t->inst.sampleRate, std::make_unique<juce::MemoryOutputStream> (data, false)))
            return nullptr;
    }
    return std::unique_ptr<juce::AudioFormatReader> (formats.createReaderFor (std::make_unique<juce::MemoryInputStream> (std::move (data))));
}

bool KitManager::readTciLayers (const juce::File& tci, std::vector<LayerModel>& layers, juce::String& error)
{
    auto t = getTci (tci, error);
    if (t == nullptr) return false;
    layers = t->layers;
    if (layers.empty()) { error = tci.getFileName() + " has no samples."; return false; }
    return true;
}

bool KitManager::loadSlotTci (int slot, const juce::File& tci, juce::String& error, bool setProgress, bool withMics)
{
    // the drum's other mic files next to it ("Kick 1 - Room - Hit.tci" with "Kick 1 - In - Hit.tci")
    const auto files = withMics ? findMicSiblings (tci) : juce::Array<juce::File> { tci };
    if (setProgress && getProgressPhase() != LoadPhase::None)
    {
        int total = 0;
        for (auto& f : files)
        {
            juce::MemoryBlock head;
            juce::FileInputStream in (f);
            if (in.openedOk()) in.readIntoMemoryBlock (head, 1024);
            total += juce::jmax (1, thruma::peekTciSampleCount ((const uint8_t*) head.getData(), head.getSize()));
        }
        setProgressTotal (total);
    }
    std::vector<LayerModel> main;
    std::vector<MicModel> mics;
    for (int i = 0; i < files.size(); ++i)
    {
        std::vector<LayerModel> layers;
        juce::String e;
        if (! readTciLayers (files[i], layers, e))
        {
            if (files[i] == tci) { error = e; return false; }
            continue;   // a broken sibling: load the rest
        }
        {
            juce::Array<juce::File> fs;
            for (auto& L : layers) fs.addArray (L.files);
            loadInParallel (fs, 0.0);   // decode now (loading bar), outside the lock
        }
        if (main.empty()) main = layers;
        else
        {
            MicModel m;
            m.name = findMicName (files[i].getFileNameWithoutExtension());
            m.layers = layers;
            mics.push_back (m);
        }
    }
    releaseTciCache();   // the samples are in memory now
    if (main.empty()) { error = tci.getFileName() + " has no samples."; return false; }

    std::lock_guard<std::recursive_mutex> l (mutex);
    givePadANote (slot);
    auto& s = slots[(size_t) slot];
    s.layers = main;
    s.micName = files.size() > 1 ? findMicName (files.getFirst().getFileNameWithoutExtension()) : juce::String();
    for (auto& m : mics)
        for (auto& old : s.mics)
            if (old.name == m.name) { m.output = old.output; m.volumeDb = old.volumeDb; m.pan = old.pan; m.mute = old.mute; }
    s.mics = mics;
    s.rrMode = RoundRobinMode::Cycle;
    if (isPadSlot (slot) && s.name.isEmpty())
    {
        // a pad with mics is named without the mic word ("Cowbell - In - Hit" -> "Cowbell - Hit")
        auto n = tci.getFileNameWithoutExtension();
        if (files.size() > 1) n = n.replace (" - " + findMicName (n), "").replace ("_" + findMicName (n), "").replace (" " + findMicName (n), "");
        s.name = n;
    }
    return true;
}

bool KitManager::saveKitFile (const juce::File& f) const
{
    return f.replaceWithText (juce::JSON::toString (toVar(), false));
}

bool KitManager::loadKitFile (const juce::File& f)
{
    const auto v = juce::JSON::parse (f.loadFileAsString());
    if (! v.isObject() || v.getProperty ("format", "").toString() != "thruma-kit") return false;
    fromVar (v);
    return true;
}

SamplePtr KitManager::playbackSample (const juce::File& f, double rate)
{
    if (aborting.load()) return nullptr;
    auto native = loadSample (f);
    if (native == nullptr) return nullptr;
    if (std::abs (native->playRate - rate) < 1e-6) return native;
    const auto key = f.getFullPathName() + "|" + juce::String (rate) + "|" + juce::String (sampleTime (f).toMilliseconds());
    {
        std::lock_guard<std::recursive_mutex> l (mutex);
        if (auto it = playCache.find (key); it != playCache.end()) return it->second;
    }
    SamplePtr s = native->withPlaybackRate (rate);   // outside the lock
    std::lock_guard<std::recursive_mutex> l (mutex);
    playCache[key] = s;
    return s;
}

int KitManager::countFiles() const
{
    std::lock_guard<std::recursive_mutex> l (mutex);
    int n = 0;
    for (auto& s : slots)
    {
        for (auto& L : s.layers) n += L.files.size();
        for (auto& m : s.mics) for (auto& L : m.layers) n += L.files.size();
    }
    return n;
}

void KitManager::loadInParallel (const juce::Array<juce::File>& files, double rate, std::map<juce::String, SamplePtr>* out)
{
    juce::Array<juce::File> todo;
    for (auto& f : files) todo.addIfNotAlreadyThere (f);
    std::mutex outMutex;
    std::atomic<int> next { 0 };
    auto work = [&]
    {
        for (;;)
        {
            const int i = next.fetch_add (1);
            if (i >= todo.size() || aborting.load()) return;
            auto sp = rate > 0.0 ? playbackSample (todo[i], rate) : loadSample (todo[i]);
            if (out != nullptr) { std::lock_guard<std::mutex> l (outMutex); (*out)[todo[i].getFullPathName()] = sp; }
        }
    };
    const int n = juce::jlimit (1, 8, (int) std::thread::hardware_concurrency() - 1);
    std::vector<std::thread> threads;
    for (int t = 1; t < juce::jmin (n, todo.size()); ++t) threads.emplace_back (work);
    work();   // this thread helps too
    for (auto& t : threads) t.join();
}

std::unique_ptr<Kit> KitManager::buildKit (double rate, juce::StringArray* missing)
{
    std::array<SlotModel, kNumKitSlots> model;
    juce::String name;
    {
        std::lock_guard<std::recursive_mutex> l (mutex);   // copy the model; load the samples without the lock
        model = slots;
        name = kitName;
    }
    // decode + convert every sample first, on several cores
    juce::Array<juce::File> all;
    for (auto& m : model)
    {
        for (auto& L : m.layers) all.addArray (L.files);
        for (auto& mic : m.mics) for (auto& L : mic.layers) all.addArray (L.files);
    }
    std::map<juce::String, SamplePtr> ready;
    loadInParallel (all, rate, &ready);

    auto kit = std::make_unique<Kit>();
    kit->name = name.toStdString();
    kit->playRate = rate;
    auto& native = *kit;
    for (int i = 0; i < kNumKitSlots && ! aborting.load(); ++i)
    {
        const auto& m = model[(size_t) i];
        auto& slot = native.slots[(size_t) i];
        slot.midiNote = m.midiNote;
        slot.rrMode = m.rrMode;
        auto build = [&] (const std::vector<LayerModel>& from, std::vector<VelocityLayer>& to)
        {
            for (auto& L : from)
            {
                VelocityLayer layer;
                layer.velLo = L.velLo;
                layer.velHi = L.velHi;
                for (auto& f : L.files)
                {
                    const auto it = ready.find (f.getFullPathName());
                    if (it != ready.end() && it->second != nullptr) layer.samples.push_back (it->second);
                    else if (missing != nullptr) missing->add (f.getFullPathName());
                }
                if (! layer.samples.empty()) to.push_back (std::move (layer));
            }
        };
        build (m.layers, slot.layers);
        for (auto& mic : m.mics)
        {
            if (slot.mics.size() >= (size_t) kMaxMics) break;
            MicSet ms;
            ms.name = mic.name.toStdString();
            build (mic.layers, ms.layers);
            slot.mics.push_back (std::move (ms));   // kept even when empty: the engine's mic numbers match the mixer's
        }
        slot.finalise();
    }
    releaseTciCache();
    return kit;
}

} // namespace thruma
