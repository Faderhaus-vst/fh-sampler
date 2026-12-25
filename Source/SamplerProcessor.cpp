#include "SamplerProcessor.h"
#include "StemModel.h"
#include "PbI18n.h"
#include "PbPlugin.h"

using namespace juce;

namespace fhs
{
    namespace
    {
        constexpr int maxVoices = 32;
        constexpr int stateVersion = 1;
    }

    //==============================================================================
    /** Datei lesen und analysieren, ohne den Message-Thread zu blockieren. */
    class SamplerProcessor::Loader : public Thread
    {
    public:
        Loader (SamplerProcessor& p, const File& f, const ValueTree& r)
            : Thread ("FH Sampler Loader"), owner (p), file (f), restore (r.createCopy()) {}

        void run() override
        {
            source = readAudioFile (file, error);
            if (source != nullptr && ! threadShouldExit())
                analysis = std::make_shared<Analysis> (analyseAudio (*source));
            done = true;
            if (! threadShouldExit())
                owner.triggerAsyncUpdate();
        }

        SamplerProcessor& owner;
        File file;
        ValueTree restore;
        SourcePtr source;
        std::shared_ptr<const Analysis> analysis;
        String error;
        std::atomic<bool> done { false };
    };

    //==============================================================================
    /** Trennt die Datei im Hintergrund in Stems (nach dem Laden, dauert einige Sekunden). */
    class SamplerProcessor::StemWorker : public Thread
    {
    public:
        StemWorker (SamplerProcessor& p, SourcePtr s, bool ai) : Thread ("FH Sampler Stems"), owner (p), src (std::move (s)), aiOnly (ai) {}
        ~StemWorker() override { cancel = true; stopThread (60000); }

        /** Neue Stems übernehmen (die Mischung wird danach neu gebaut, auch bei gleicher Maske). */
        void publish (const StemPtr& st, int quality)
        {
            if (st == nullptr || threadShouldExit() || cancel.load())
                return;
            {
                const ScopedLock sl (owner.modelLock);
                if (owner.source != src)
                    return;
                owner.stemSet = st;
                owner.mixMask = -1;
            }
            owner.stemQualityValue = quality;
            ++owner.modelVersion;
            owner.wakeRenderer();
        }

        void run() override
        {
            // 1. schon einmal mit KI getrennt? Dann aus dem Zwischenspeicher (Sekunden statt Minuten)
            const auto key = ai::cacheKey (*src);
            owner.stemPhaseValue = 4;
            if (auto cached = ai::loadCache (key, *src))
            {
                publish (cached, 2);
                owner.stemPhaseValue = 0;
                return;
            }
            // 2. sofort brauchbar: klassische Trennung (schnell)
            if (! aiOnly)
            {
                owner.stemPhaseValue = 1;
                owner.stemProgressValue = 0.0f;
                publish (separateStems (*src, cancel, owner.stemProgressValue), 1);
            }
            // 3. mit KI-Modell: Demucs im Hintergrund, ersetzt danach die klassischen Stems
            if (! cancel.load() && (aiOnly || ai::autoAi()) && ai::modelInstalled() && aiStemsSupported())
            {
                owner.stemPhaseValue = 2;
                owner.stemProgressValue = 0.0f;
                String err;
                auto st = separateStemsAI (*src, ai::modelFile(), cancel, owner.stemProgressValue, err);
                if (st != nullptr)
                {
                    publish (st, 2);
                    if (! cancel.load())
                        ai::saveCache (key, *st, src->sampleRate);
                }
                else if (! cancel.load())
                    owner.stemError = "error.aiStems";
                if (st == nullptr && aiOnly && ! cancel.load())   // ohne klassische Stems nicht ganz ohne dastehen
                    publish (separateStems (*src, cancel, owner.stemProgressValue), 1);
            }
            owner.stemPhaseValue = 0;
            ++owner.modelVersion;
        }

        SamplerProcessor& owner;
        SourcePtr src;
        bool aiOnly = false;
        std::atomic<bool> cancel { false };
    };

    //==============================================================================
    /** Lädt das KI-Modell (ca. 84 MB) im Hintergrund, unabhängig von der Datei. */
    class SamplerProcessor::ModelDownloader : public Thread
    {
    public:
        explicit ModelDownloader (SamplerProcessor& p) : Thread ("FH Sampler Model Download"), owner (p) {}
        ~ModelDownloader() override { cancel = true; stopThread (20000); }

        void run() override
        {
            String err;
            ok = ai::downloadModel (owner.downloadProgress, cancel, err);
            if (! ok) owner.stemError = err;
            finished = true;
            owner.downloadDone = true;
            ++owner.modelVersion;
            owner.triggerAsyncUpdate();
        }

        SamplerProcessor& owner;
        std::atomic<bool> cancel { false }, finished { false };
        bool ok = false;
    };

    //==============================================================================
    /** Gleicht "soll" (Modell + Host-Tempo) mit den gerechneten Pads ab. */
    class SamplerProcessor::Renderer : public Thread
    {
    public:
        explicit Renderer (SamplerProcessor& p) : Thread ("FH Sampler Render"), owner (p) {}

        void run() override
        {
            while (! threadShouldExit())
            {
                owner.drainReleased();
                const bool busy = step();
                idle = ! busy;
                if (! busy)
                    wait (40);
            }
        }

        /** Ein Pad rechnen, falls eines veraltet ist. true = es gab etwas zu tun. */
        bool step()
        {
            if (owner.rebuildMix())
                return true;

            std::array<RenderSpec, maxPads> want;
            RenderSpec throughWant;
            SourcePtr src;
            int n = 0, first = 0;
            bool through = false;
            {
                const ScopedLock sl (owner.modelLock);
                src = owner.mixSource != nullptr ? owner.mixSource : owner.source;
                n = owner.numPads();
                first = jlimit (0, n - 1, owner.selectedPad);
                for (int i = 0; i < n; ++i)
                    want[(size_t) i] = owner.specFor (i);
                through = owner.playMode() == 2;
                throughWant = owner.throughSpec();
            }
            if (src == nullptr)
            {
                const SpinLock::ScopedLockType l (owner.slotLock);
                bool any = owner.throughSlot != nullptr;
                owner.throughSlot = nullptr;
                for (auto& s : owner.slots)
                    if (s != nullptr) { s = nullptr; any = true; }
                return any;
            }
            if (through)
            {
                Rendered::Ptr cur;
                {
                    const SpinLock::ScopedLockType l (owner.slotLock);
                    cur = owner.throughSlot;
                }
                if (cur == nullptr || cur->spec != throughWant)
                {
                    auto fresh = renderPad (src, throughWant);
                    const SpinLock::ScopedLockType l (owner.slotLock);
                    owner.throughSlot = fresh;
                    return true;
                }
            }
            for (int k = 0; k < n; ++k)
            {
                const int i = (first + k) % n;   // gewähltes Pad zuerst
                Rendered::Ptr cur;
                {
                    const SpinLock::ScopedLockType l (owner.slotLock);
                    cur = owner.slots[(size_t) i];
                }
                if (cur != nullptr && cur->spec == want[(size_t) i])
                    continue;
                auto fresh = renderPad (src, want[(size_t) i]);
                {
                    const SpinLock::ScopedLockType l (owner.slotLock);
                    owner.slots[(size_t) i] = fresh;
                }
                return true;   // danach das Modell neu lesen (es kann sich inzwischen geändert haben)
            }
            return false;
        }

        SamplerProcessor& owner;
        std::atomic<bool> idle { false };
    };

    //==============================================================================
    struct SamplerProcessor::Voice
    {
        bool active = false;
        int pad = -1, note = -1;
        Rendered::Ptr buf;
        double pos = 0.0, inc = 1.0;
        ADSR env;
        float velocity = 1.0f;
        bool oneShot = false;
        bool through = false;   // Durchlaufen: Mono stoppt sie nicht, läuft bis Note-Off
        bool stealing = false;
        float steal = 1.0f, stealStep = 0.0f;
        uint64 order = 0;
        // Zustandsvariablen-Filter (TPT), je Kanal
        float ic1[2] {}, ic2[2] {};
    };

    //==============================================================================
    SamplerProcessor::SamplerProcessor()
        : AudioProcessor (BusesProperties().withOutput ("Output", AudioChannelSet::stereo(), true)),
          params (*this, nullptr, "PARAMS", createLayout())
    {
        for (int i = 0; i < maxPads; ++i)
        {
            pads[(size_t) i].colour = i % numColours;
            publishPadLive (i);
        }
        for (int i = 0; i < maxVoices; ++i)
            voices.push_back (std::make_unique<Voice>());
        for (auto& n : noteToPad)
            n = -1;
        publishNotes();
        renderer = std::make_unique<Renderer> (*this);
        renderer->startThread (Thread::Priority::low);
    }

    SamplerProcessor::~SamplerProcessor()
    {
        cancelPendingUpdate();
        if (loader != nullptr)
            loader->stopThread (10000);
        stemWorker = nullptr;
        downloader = nullptr;
        renderer->stopThread (10000);
    }

    AudioProcessorValueTreeState::ParameterLayout SamplerProcessor::createLayout()
    {
        AudioProcessorValueTreeState::ParameterLayout layout;
        layout.add (std::make_unique<pb::Translated<AudioParameterInt>> (ParameterID { "key", 1 }, "param.key", -12, 12, 0,
                                                                          AudioParameterIntAttributes().withLabel ("st")));
        layout.add (std::make_unique<pb::Translated<AudioParameterInt>> (ParameterID { "detune", 1 }, "param.detune", -50, 50, 0,
                                                                          AudioParameterIntAttributes().withLabel ("ct")));
        layout.add (pb::boolParam ("sync", "param.sync", true));
        layout.add (pb::choiceParam ("playMode", "param.playMode", { "choice.playMode.hold", "choice.playMode.oneShot", "choice.playMode.through" }, 0));
        layout.add (pb::choiceParam ("voiceMode", "param.voiceMode", { "choice.voiceMode.poly", "choice.voiceMode.mono" }, 0));
        layout.add (pb::choiceParam ("pads", "param.pads", { "16", "32" }, 0));
        return layout;
    }

    bool SamplerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
    {
        const auto out = layouts.getMainOutputChannelSet();
        return out == AudioChannelSet::stereo() || out == AudioChannelSet::mono();
    }

    int SamplerProcessor::numPads() const
    {
        return params.getRawParameterValue ("pads")->load() > 0.5f ? 32 : 16;
    }

    int SamplerProcessor::playMode() const
    {
        return jlimit (0, 2, (int) std::lround (params.getRawParameterValue ("playMode")->load()));
    }

    bool SamplerProcessor::isSynced() const
    {
        return params.getRawParameterValue ("sync")->load() > 0.5f;
    }

    //==============================================================================
    RenderSpec SamplerProcessor::specFor (int i) const
    {
        const auto& p = pads[(size_t) i];
        RenderSpec s;
        s.source = playSource();
        s.start = p.start;
        s.end = p.end;
        s.reverse = p.reverse;
        s.keepTempo = p.keepTempo;
        double speed = 1.0;
        const double host = std::round (hostBpm.load() * 100.0) / 100.0;   // Zittern des Host-Tempos ignorieren
        if (isSynced() && host > 1.0 && grid.bpm > 1.0)
            speed = host / grid.bpm;
        speed *= 1.0 + p.tempo / 100.0;
        s.speed = std::round (speed * 1.0e5) / 1.0e5;
        s.semitones = params.getRawParameterValue ("key")->load() + params.getRawParameterValue ("detune")->load() / 100.0 + p.pitch;
        return s;
    }

    RenderSpec SamplerProcessor::throughSpec() const
    {
        RenderSpec s;
        s.source = playSource();
        s.start = 0;
        s.end = source != nullptr ? source->length() : 0;
        s.keepTempo = true;
        double speed = 1.0;
        const double host = std::round (hostBpm.load() * 100.0) / 100.0;
        if (isSynced() && host > 1.0 && grid.bpm > 1.0)
            speed = host / grid.bpm;
        s.speed = std::round (speed * 1.0e5) / 1.0e5;
        s.semitones = params.getRawParameterValue ("key")->load() + params.getRawParameterValue ("detune")->load() / 100.0;
        return s;
    }

    //==============================================================================
    int SamplerProcessor::padNote (int i) const
    {
        const auto& p = pads[(size_t) jlimit (0, maxPads - 1, i)];
        return jlimit (0, 127, p.note >= 0 ? p.note : firstNote + i);
    }

    void SamplerProcessor::publishNotes()
    {
        std::array<int, 128> map;
        map.fill (-1);
        for (int i = 0; i < maxPads; ++i)
            if (map[(size_t) padNote (i)] < 0)
                map[(size_t) padNote (i)] = i;
        for (int n = 0; n < 128; ++n)
            noteToPad[(size_t) n] = map[(size_t) n];
    }

    void SamplerProcessor::normaliseNotes()
    {
        // eigene Noten zuerst, dann die Noten der Plätze; doppelte bekommen die nächste freie Note
        std::array<bool, 128> used {};
        for (int i = 0; i < maxPads; ++i)
        {
            auto& p = pads[(size_t) i];
            if (p.note == firstNote + i) p.note = -1;
            if (p.note >= 0)
            {
                if (used[(size_t) p.note]) p.note = -1;
                else used[(size_t) p.note] = true;
            }
        }
        for (int i = 0; i < maxPads; ++i)
        {
            auto& p = pads[(size_t) i];
            if (p.note >= 0) continue;
            int n = firstNote + i;
            if (used[(size_t) n])
            {
                n = 0;
                for (int k = firstNote; k < firstNote + 128; ++k)
                    if (! used[(size_t) (k % 128)]) { n = k % 128; break; }
                p.note = n;
            }
            used[(size_t) n] = true;
        }
    }

    void SamplerProcessor::setPadNote (int i, int note)
    {
        if (i < 0 || i >= maxPads)
            return;
        {
            const ScopedLock sl (modelLock);
            const int target = note < 0 ? firstNote + i : jlimit (0, 127, note);
            const int old = padNote (i);
            for (int j = 0; j < maxPads; ++j)
                if (j != i && padNote (j) == target)
                    pads[(size_t) j].note = old;     // tauschen: das andere Pad bekommt die bisherige Note
            pads[(size_t) i].note = target;
            normaliseNotes();
        }
        publishNotes();
        changed();
    }

    void SamplerProcessor::swapPads (int a, int b)
    {
        if (a == b || a < 0 || b < 0 || a >= maxPads || b >= maxPads)
            return;
        {
            const ScopedLock sl (modelLock);
            std::swap (pads[(size_t) a], pads[(size_t) b]);
            normaliseNotes();
        }
        {
            const SpinLock::ScopedLockType l (slotLock);   // schon gerechnete Ausschnitte mitnehmen (kein Neurechnen)
            std::swap (slots[(size_t) a], slots[(size_t) b]);
        }
        publishPadLive (a);
        publishPadLive (b);
        publishNotes();
        selectedPad = b;
        changed();
    }

    //==============================================================================
    void SamplerProcessor::startStems (bool aiOnly)
    {
        stemWorker = nullptr;
        stemProgressValue = 0.0f;
        stemPhaseValue = 0;
        if (! aiOnly)
            stemQualityValue = 0;
        if (source == nullptr)
            return;
        stemWorker = std::make_unique<StemWorker> (*this, source, aiOnly);
        stemWorker->startThread (Thread::Priority::low);
    }

    void SamplerProcessor::requestAiStems()
    {
        if (source == nullptr || stemQualityValue.load() == 2 || stemPhaseValue.load() == 2 || stemPhaseValue.load() == 4)
            return;
        if (! aiStemsSupported())
        {
            stemError = "error.aiCpu";
            ++modelVersion;
            return;
        }
        if (ai::modelInstalled())
        {
            if (stemPhaseValue.load() == 0)
                startStems (true);
            return;
        }
        if (isDownloadingModel())
            return;
        stemError = {};
        downloader = nullptr;
        downloadDone = false;
        downloadProgress = 0.0f;
        stemPhaseValue = 3;
        downloader = std::make_unique<ModelDownloader> (*this);
        downloader->startThread (Thread::Priority::low);
        ++modelVersion;
    }

    bool SamplerProcessor::waitForStemQuality (int quality, int timeoutMs)
    {
        const auto end = Time::getMillisecondCounter() + (uint32) timeoutMs;
        while (stemQualityValue.load() < quality)
        {
            if (Time::getMillisecondCounter() > end)
                return false;
            if (downloadDone.load())   // Tests ohne Nachrichtenschleife: Download-Ende selbst verarbeiten
                handleAsyncUpdate();
            Thread::sleep (20);
        }
        return true;
    }

    bool SamplerProcessor::waitForStems (int timeoutMs)
    {
        const auto end = Time::getMillisecondCounter() + (uint32) timeoutMs;
        while (! stemsReady())
        {
            if (Time::getMillisecondCounter() > end)
                return false;
            Thread::sleep (10);
        }
        return true;
    }

    void SamplerProcessor::setStemMask (int mask)
    {
        stemMask = jlimit (0, (int) allStems, mask);
        changed();
    }

    std::shared_ptr<const WaveSummary> SamplerProcessor::getMixWave() const
    {
        const ScopedLock sl (modelLock);
        return mixWave;
    }

    bool SamplerProcessor::rebuildMix()
    {
        SourcePtr src;
        StemPtr st;
        std::shared_ptr<const Analysis> an;
        int have = allStems;
        const int want = stemMask.load();
        {
            const ScopedLock sl (modelLock);
            src = source;
            st = stemSet;
            an = analysis;
            have = mixMask;
        }
        if (src == nullptr || st == nullptr || want == have)
            return false;
        SourcePtr mix;
        std::shared_ptr<const WaveSummary> wave;
        if (want != allStems)
        {
            mix = mixStems (*src, *st, want);
            if (an != nullptr)
                wave = std::make_shared<WaveSummary> (summariseMix (*mix, an->wave));
        }
        {
            const ScopedLock sl (modelLock);
            if (source != src)
                return true;
            retiredMix = mixSource;   // Audio-Thread kann noch einen Block lang darauf zeigen
            mixSource = mix;
            mixMask = want;
            mixWave = wave;
            audioSource = playSource();
        }
        ++modelVersion;
        return true;
    }

    void SamplerProcessor::wakeRenderer()
    {
        if (renderer != nullptr)
            renderer->notify();
    }

    void SamplerProcessor::changed()
    {
        ++modelVersion;
        wakeRenderer();
    }

    void SamplerProcessor::publishPadLive (int i)
    {
        const auto& p = pads[(size_t) i];
        auto& l = live[(size_t) i];
        l.gain = p.levelDb <= -59.9f ? 0.0f : Decibels::decibelsToGain (p.levelDb);
        l.filter = p.filter;
        l.attackMs = p.attackMs;
        l.releaseMs = p.releaseMs;
        l.start = p.start;
    }

    //==============================================================================
    void SamplerProcessor::setPendingState (const ValueTree& t)
    {
        const ScopedLock sl (stateLock);
        pendingState = t.isValid() ? t.createCopy() : ValueTree();
    }

    void SamplerProcessor::loadFile (const File& file)
    {
        // Pfad sofort festhalten: speichert der Host jetzt, ist die Datei im Projekt (Pads schneidet die Analyse neu)
        ValueTree pending ("FHSampler");
        pending.setProperty ("file", file.getFullPathName(), nullptr);
        setPendingState (pending);
        lastError = {};
        if (loader != nullptr)
            loader->stopThread (10000);
        loading = true;
        ++modelVersion;
        loader = std::make_unique<Loader> (*this, file, ValueTree());
        loader->startThread();
    }

    bool SamplerProcessor::loadFileSync (const File& file)
    {
        String err;
        auto src = readAudioFile (file, err);
        if (src == nullptr)
        {
            lastError = err;
            return false;
        }
        install (src, std::make_shared<Analysis> (analyseAudio (*src)), {});
        return true;
    }

    void SamplerProcessor::loadSourceSync (SourcePtr src)
    {
        install (src, std::make_shared<Analysis> (analyseAudio (*src)), {});
    }

    bool SamplerProcessor::waitForLoad (int timeoutMs)
    {
        const auto end = Time::getMillisecondCounter() + (uint32) timeoutMs;
        while (loader != nullptr && ! loader->done)
        {
            if (Time::getMillisecondCounter() > end)
                return false;
            Thread::sleep (5);
        }
        cancelPendingUpdate();
        handleAsyncUpdate();
        return ! loading.load();
    }

    void SamplerProcessor::handleAsyncUpdate()
    {
        if (downloadDone.exchange (false))
        {
            const bool ok = downloader != nullptr && downloader->ok;
            if (downloader != nullptr) downloader->stopThread (2000);
            downloader = nullptr;
            if (stemPhaseValue.load() == 3) stemPhaseValue = 0;
            if (ok && source != nullptr && stemQualityValue.load() < 2)
                startStems (true);
            ++modelVersion;
        }
        if (loader == nullptr || ! loader->done)
            return;
        auto l = std::move (loader);
        l->stopThread (1000);
        loading = false;
        if (l->source == nullptr || l->analysis == nullptr)
        {
            lastError = l->error.isNotEmpty() ? l->error : String ("error.read");
            ++modelVersion;
            return;
        }
        install (l->source, l->analysis, l->restore);
    }

    void SamplerProcessor::install (SourcePtr src, std::shared_ptr<const Analysis> an, const ValueTree& restore)
    {
        {
            const ScopedLock sl (modelLock);
            retiredSource = source;   // Audio-Thread kann noch einen Block lang darauf zeigen
            source = src;
            analysis = an;
            grid = {};
            grid.sampleRate = src->sampleRate;
            grid.bpm = an->bpm;
            grid.offset = an->offset;
            fileKey = an->key;
            lastError = {};
            loading = false;
            stemSet = nullptr;
            retiredMix = mixSource;
            mixSource = nullptr;
            mixMask = allStems;
            mixWave = nullptr;
        }
        stemWorker = nullptr;
        audioSource = src.get();
        previewOn = false;

        if (restore.isValid() && restore.getNumChildren() > 0)
        {
            const ScopedLock sl (modelLock);
            grid.bpm = (double) restore.getProperty ("bpm", grid.bpm);
            grid.offset = (double) restore.getProperty ("offset", grid.offset);
            fileKey = (int) restore.getProperty ("key", fileKey);
            sliceMode = (SliceMode) jlimit (0, 3, (int) restore.getProperty ("mode", 0));
            selectedPad = jlimit (0, maxPads - 1, (int) restore.getProperty ("selected", 0));
            stemMask = jlimit (0, (int) allStems, (int) restore.getProperty ("stems", (int) allStems));
            for (auto child : restore)
            {
                if (! child.hasType ("Pad"))
                    continue;
                const int i = child.getProperty ("i", -1);
                if (i < 0 || i >= maxPads)
                    continue;
                auto& p = pads[(size_t) i];
                p.start = jlimit<int64> (0, src->length(), (int64) child.getProperty ("start", 0));
                p.end = jlimit<int64> (p.start, src->length(), (int64) child.getProperty ("end", 0));
                p.name = child.getProperty ("name", "").toString();
                p.colour = jlimit (0, numColours - 1, (int) child.getProperty ("colour", i % numColours));
                p.levelDb = child.getProperty ("level", 0.0f);
                p.filter = child.getProperty ("filter", 0.0f);
                p.attackMs = child.getProperty ("attack", 1.0f);
                p.releaseMs = child.getProperty ("release", 40.0f);
                p.pitch = child.getProperty ("pitch", 0);
                p.tempo = child.getProperty ("tempo", 0.0f);
                p.reverse = child.getProperty ("reverse", false);
                p.keepTempo = child.getProperty ("keepTempo", true);
                p.note = jlimit (-1, 127, (int) child.getProperty ("note", -1));
            }
            normaliseNotes();
            for (int i = 0; i < maxPads; ++i)
                publishPadLive (i);
            changed();
        }
        else
        {
            for (int i = 0; i < maxPads; ++i)
            {
                pads[(size_t) i] = {};
                pads[(size_t) i].colour = i % numColours;
                publishPadLive (i);
            }
            selectedPad = 0;
            stemMask = allStems;
            autoSlice (SliceMode::transients);
        }
        publishNotes();
        startStems();
        setPendingState ({});   // ab jetzt bildet das Modell den Zustand ab
    }

    void SamplerProcessor::ejectFile()
    {
        if (loader != nullptr)
            loader->stopThread (10000);
        loader = nullptr;
        stemWorker = nullptr;
        stemQualityValue = 0;
        stemPhaseValue = isDownloadingModel() ? 3 : 0;
        loading = false;
        previewOn = false;
        setPendingState ({});
        {
            const ScopedLock sl (modelLock);
            retiredSource = source;
            source = nullptr;
            analysis = nullptr;
            stemSet = nullptr;
            retiredMix = mixSource;
            mixSource = nullptr;
            mixMask = allStems;
            mixWave = nullptr;
            fileKey = -1;
            lastError = {};
            for (int i = 0; i < maxPads; ++i)
            {
                pads[(size_t) i] = {};
                pads[(size_t) i].colour = i % numColours;
                publishPadLive (i);
            }
        }
        audioSource = nullptr;
        changed();
    }

    //==============================================================================
    void SamplerProcessor::setOriginalBpm (double bpm)
    {
        if (analysis == nullptr || bpm < 20.0 || bpm > 400.0)
            return;
        {
            const ScopedLock sl (modelLock);
            grid.bpm = bpm;
            grid.offset = findBarOffset (*analysis, bpm);
        }
        changed();
    }

    void SamplerProcessor::setFileKey (int key)
    {
        fileKey = jlimit (-1, 23, key);
        changed();
    }

    double SamplerProcessor::findTempoInRange (double minBpm, double maxBpm) const
    {
        return analysis != nullptr ? searchTempo (*analysis, minBpm, maxBpm) : 0.0;
    }

    //==============================================================================
    void SamplerProcessor::setPad (int i, const PadSettings& s)
    {
        if (i < 0 || i >= maxPads)
            return;
        {
            const ScopedLock sl (modelLock);
            pads[(size_t) i] = s;
            const auto len = source != nullptr ? source->length() : (int64) 0;
            auto& p = pads[(size_t) i];
            p.start = jlimit<int64> (0, len, p.start);
            p.end = jlimit<int64> (p.start, len, p.end);
            p.levelDb = jlimit (-60.0f, 6.0f, p.levelDb);
            p.filter = jlimit (-1.0f, 1.0f, p.filter);
            p.attackMs = jlimit (0.0f, 2000.0f, p.attackMs);
            p.releaseMs = jlimit (1.0f, 5000.0f, p.releaseMs);
            p.pitch = jlimit (-24, 24, p.pitch);
            p.tempo = jlimit (-50.0f, 100.0f, p.tempo);
            p.note = jlimit (-1, 127, p.note);
            normaliseNotes();
        }
        publishPadLive (i);
        publishNotes();
        changed();
    }

    void SamplerProcessor::setPadStart (int i, int64 s)
    {
        auto p = getPad (i);
        p.start = jlimit<int64> (0, std::max<int64> (0, p.end - 16), s);
        setPad (i, p);
    }

    void SamplerProcessor::setPadEnd (int i, int64 e)
    {
        auto p = getPad (i);
        p.end = std::max<int64> (p.start + 16, e);
        setPad (i, p);
    }

    String SamplerProcessor::padDisplayName (int i) const
    {
        const auto& p = getPad (i);
        if (p.name.isNotEmpty())
            return p.name;
        if (p.length() <= 0)
            return "-";
        return positionName (p.start, grid);
    }

    void SamplerProcessor::setSelectedPad (int i)
    {
        selectedPad = jlimit (0, maxPads - 1, i);
        ++modelVersion;
    }

    void SamplerProcessor::autoSlice (SliceMode mode)
    {
        if (analysis == nullptr)
            return;
        sliceMode = mode;
        if (mode == SliceMode::random)
            randomSeed = randomSeed * 1664525u + 1013904223u;
        const int n = numPads();
        const auto slices = fhs::autoSlice (mode, n, *analysis, grid, randomSeed);
        {
            const ScopedLock sl (modelLock);
            for (int i = 0; i < n; ++i)
            {
                auto& p = pads[(size_t) i];
                if (i < (int) slices.size()) { p.start = slices[(size_t) i].start; p.end = slices[(size_t) i].end; }
                else                         { p.start = p.end = 0; }
                p.name = {};   // automatischer Name passt zum neuen Ausschnitt
            }
        }
        for (int i = 0; i < n; ++i)
            publishPadLive (i);
        changed();
    }

    void SamplerProcessor::triggerPad (int pad, bool on)
    {
        const SpinLock::ScopedLockType l (uiEventLock);
        if (numUiEvents < (int) uiEvents.size())
            uiEvents[(size_t) numUiEvents++] = { pad, on, padNote (pad) };
    }

    void SamplerProcessor::togglePreview()
    {
        if (previewOn)
            previewOn = false;
        else if (audioSource.load() != nullptr)
        {
            previewRestart = true;
            previewOn = true;
        }
        ++modelVersion;
    }

    Rendered::Ptr SamplerProcessor::getRendered (int pad) const
    {
        const SpinLock::ScopedLockType l (slotLock);
        return slots[(size_t) jlimit (0, maxPads - 1, pad)];
    }

    bool SamplerProcessor::waitForRender (int timeoutMs)
    {
        const auto end = Time::getMillisecondCounter() + (uint32) timeoutMs;
        while (Time::getMillisecondCounter() < end)
        {
            bool ready = true;
            {
                const ScopedLock sl (modelLock);
                for (int i = 0; i < numPads() && ready; ++i)
                {
                    const auto want = specFor (i);
                    const SpinLock::ScopedLockType l (slotLock);
                    ready = slots[(size_t) i] != nullptr && slots[(size_t) i]->spec == want;
                }
                if (ready && stemSet != nullptr && mixMask != stemMask.load())
                    ready = false;   // Mischung zur Stem-Maske noch nicht gebaut
                if (ready && playMode() == 2)
                {
                    const auto want = throughSpec();
                    const SpinLock::ScopedLockType l (slotLock);
                    ready = throughSlot != nullptr && throughSlot->spec == want;
                }
                if (source == nullptr)
                    ready = true;
            }
            if (ready)
                return true;
            wakeRenderer();
            Thread::sleep (5);
        }
        return false;
    }

    double SamplerProcessor::getPlayPosition (int& pad) const
    {
        pad = playPad.load();
        return playPos.load();
    }

    //==============================================================================
    void SamplerProcessor::releaseLater (Rendered::Ptr& p)
    {
        if (p == nullptr)
            return;
        int s1, n1, s2, n2;
        releaseFifo.prepareToWrite (1, s1, n1, s2, n2);
        if (n1 > 0)
        {
            releaseQueue[(size_t) s1] = std::move (p);
            releaseFifo.finishedWrite (1);
        }
        p = nullptr;   // Warteschlange voll (kommt praktisch nicht vor): dann hier
    }

    void SamplerProcessor::drainReleased()
    {
        int s1, n1, s2, n2;
        releaseFifo.prepareToRead (releaseFifo.getNumReady(), s1, n1, s2, n2);
        for (int i = 0; i < n1; ++i) releaseQueue[(size_t) (s1 + i)] = nullptr;
        for (int i = 0; i < n2; ++i) releaseQueue[(size_t) (s2 + i)] = nullptr;
        releaseFifo.finishedRead (n1 + n2);
    }

    //==============================================================================
    void SamplerProcessor::prepareToPlay (double sampleRate, int)
    {
        currentRate = sampleRate;
        for (auto& v : voices)
        {
            v->env.setSampleRate (sampleRate);
            if (v->active)
                releaseLater (v->buf);
            v->active = false;
        }
    }

    void SamplerProcessor::startVoice (int pad, float velocity, int note)
    {
        if (pad < 0 || pad >= numPads())
            return;
        const int mode = playMode();
        const bool through = mode == 2;
        Rendered::Ptr buf;
        {
            const SpinLock::ScopedLockType l (slotLock);
            buf = through ? throughSlot : slots[(size_t) pad];
        }
        if (buf == nullptr || buf->samples().getNumSamples() < 2)
            return;
        // Durchlaufen: ab dem Anfang des Pads in der ganzen Mischung (rückwärts gibt es dort nicht)
        double startPos = 0.0;
        if (through)
        {
            const auto len = (double) std::max<int64> (1, buf->spec.end - buf->spec.start);
            startPos = (double) jlimit<int64> (0, buf->spec.end, live[(size_t) pad].start.load()) * buf->samples().getNumSamples() / len;
        }

        // Mono: ein neues Pad beendet die vorigen - außer Stimmen im Modus Durchlaufen (und Durchlaufen beendet keine)
        const bool mono = params.getRawParameterValue ("voiceMode")->load() > 0.5f;
        if (mono && ! through)
            for (auto& v : voices)
                if (v->active && ! v->stealing && ! v->through)
                {
                    v->stealing = true;
                    v->stealStep = 1.0f / (float) (0.005 * currentRate);
                }

        Voice* target = nullptr;
        for (auto& v : voices)
            if (! v->active) { target = v.get(); break; }
        if (target == nullptr)
        {
            target = voices.front().get();
            for (auto& v : voices)
                if (v->order < target->order) target = v.get();
            releaseLater (target->buf);
        }

        auto& v = *target;
        v.active = true;
        v.pad = pad;
        v.note = note;
        v.buf = std::move (buf);
        v.pos = startPos;
        v.inc = v.buf->sampleRate / currentRate;
        v.velocity = velocity;
        v.oneShot = mode == 1;
        v.through = through;
        v.stealing = false;
        v.steal = 1.0f;
        v.order = ++noteCounter;
        std::fill (std::begin (v.ic1), std::end (v.ic1), 0.0f);
        std::fill (std::begin (v.ic2), std::end (v.ic2), 0.0f);
        const auto& l = live[(size_t) pad];
        ADSR::Parameters ep;
        ep.attack = l.attackMs.load() / 1000.0f;
        ep.decay = 0.0f;
        ep.sustain = 1.0f;
        ep.release = jmax (0.001f, l.releaseMs.load() / 1000.0f);
        v.env.setSampleRate (currentRate);
        v.env.setParameters (ep);
        v.env.reset();
        v.env.noteOn();
    }

    void SamplerProcessor::stopNote (int note)
    {
        for (auto& v : voices)
            if (v->active && v->note == note && ! v->oneShot)
                v->env.noteOff();
    }

    void SamplerProcessor::renderVoices (AudioBuffer<float>& out, int start, int num)
    {
        if (num <= 0)
            return;
        const int chans = out.getNumChannels();
        float* L = out.getWritePointer (0);
        float* R = chans > 1 ? out.getWritePointer (1) : nullptr;

        for (auto& vp : voices)
        {
            auto& v = *vp;
            if (! v.active)
                continue;
            const auto& a = v.buf->samples();
            const int len = a.getNumSamples();
            const float* x0 = a.getReadPointer (0);
            const float* x1 = a.getReadPointer (1);
            const auto& l = live[(size_t) v.pad];
            const float gain = l.gain.load() * v.velocity;
            bool lowpass = false, filterOn = false;
            const float fc = filterCutoff (l.filter.load(), lowpass, filterOn);
            float g = 0.0f, k = 1.4142f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
            if (filterOn)
            {
                g = std::tan (MathConstants<float>::pi * jmin (fc, 0.45f * (float) currentRate) / (float) currentRate);
                a1 = 1.0f / (1.0f + g * (g + k));
                a2 = g * a1;
                a3 = g * a2;
            }
            const double fadeLen = 0.002 * v.buf->sampleRate;   // 2 ms Ausblenden am Ende (kein Knacken)

            for (int i = 0; i < num; ++i)
            {
                if (v.pos >= len - 1 || (! v.env.isActive()) || (v.stealing && v.steal <= 0.0f))
                {
                    v.active = false;
                    releaseLater (v.buf);
                    break;
                }
                const int idx = (int) v.pos;
                const float f = (float) (v.pos - idx);
                float sl = x0[idx] + f * (x0[idx + 1] - x0[idx]);
                float sr = x1[idx] + f * (x1[idx + 1] - x1[idx]);
                float amp = gain * v.env.getNextSample();
                const double remain = (len - 1) - v.pos;
                if (remain < fadeLen)
                    amp *= (float) (remain / fadeLen);
                if (v.stealing)
                {
                    amp *= v.steal;
                    v.steal -= v.stealStep;
                }
                if (filterOn)
                {
                    float* io[2] { &sl, &sr };
                    for (int c = 0; c < 2; ++c)
                    {
                        const float v0 = *io[c];
                        const float v3 = v0 - v.ic2[c];
                        const float v1 = a1 * v.ic1[c] + a2 * v3;
                        const float v2 = v.ic2[c] + a2 * v.ic1[c] + a3 * v3;
                        v.ic1[c] = 2.0f * v1 - v.ic1[c];
                        v.ic2[c] = 2.0f * v2 - v.ic2[c];
                        *io[c] = lowpass ? v2 : v0 - k * v1 - v2;
                    }
                }
                if (R != nullptr)
                {
                    L[start + i] += sl * amp;
                    R[start + i] += sr * amp;
                }
                else
                    L[start + i] += 0.5f * (sl + sr) * amp;
                v.pos += v.inc;
            }
        }

        // ganze Datei vorhören
        if (previewOn.load())
        {
            const auto* src = audioSource.load();
            if (src == nullptr)
                previewOn = false;
            else
            {
                if (previewRestart.exchange (false))
                    previewPos = 0.0;
                const double inc = src->sampleRate / currentRate;
                const int len = src->audio.getNumSamples();
                const float* x0 = src->audio.getReadPointer (0);
                const float* x1 = src->audio.getReadPointer (1);
                for (int i = 0; i < num; ++i)
                {
                    if (previewPos >= len - 1)
                    {
                        previewOn = false;
                        break;
                    }
                    const int idx = (int) previewPos;
                    const float f = (float) (previewPos - idx);
                    const float sl = x0[idx] + f * (x0[idx + 1] - x0[idx]);
                    const float sr = x1[idx] + f * (x1[idx + 1] - x1[idx]);
                    if (R != nullptr) { L[start + i] += sl; R[start + i] += sr; }
                    else              L[start + i] += 0.5f * (sl + sr);
                    previewPos += inc;
                }
            }
        }
    }

    void SamplerProcessor::processBlock (AudioBuffer<float>& buffer, MidiBuffer& midi)
    {
        ScopedNoDenormals noDenormals;
        buffer.clear();

        if (testBpm <= 0.0)
            if (auto* ph = getPlayHead())
                if (auto pos = ph->getPosition())
                    if (auto bpm = pos->getBpm())
                        if (*bpm > 1.0 && std::abs (*bpm - hostBpm.load()) > 1.0e-4)
                        {
                            hostBpm = *bpm;
                            wakeRenderer();
                        }

        // Pad-Klicks aus dem Editor
        {
            std::array<UiEvent, 64> ev;
            int n = 0;
            {
                const SpinLock::ScopedTryLockType l (uiEventLock);
                if (l.isLocked())
                {
                    n = numUiEvents;
                    std::copy (uiEvents.begin(), uiEvents.begin() + n, ev.begin());
                    numUiEvents = 0;
                }
            }
            for (int i = 0; i < n; ++i)
            {
                if (ev[(size_t) i].on) startVoice (ev[(size_t) i].pad, 0.85f, ev[(size_t) i].note);
                else                   stopNote (ev[(size_t) i].note);
            }
        }

        int pos = 0;
        for (const auto m : midi)
        {
            const int t = jlimit (0, buffer.getNumSamples(), m.samplePosition);
            renderVoices (buffer, pos, t - pos);
            pos = t;
            const auto msg = m.getMessage();
            if (msg.isNoteOn())
                startVoice (noteToPad[(size_t) msg.getNoteNumber()].load(), msg.getFloatVelocity(), msg.getNoteNumber());
            else if (msg.isNoteOff())
                stopNote (msg.getNoteNumber());
            else if (msg.isAllNotesOff() || msg.isAllSoundOff())
                for (auto& v : voices)
                    if (v->active) { v->stealing = true; v->stealStep = 1.0f / (float) (0.005 * currentRate); }
        }
        renderVoices (buffer, pos, buffer.getNumSamples() - pos);

        // Anzeige: zuletzt gestartete Stimme
        uint32 mask = 0;
        const Voice* newest = nullptr;
        for (auto& v : voices)
            if (v->active)
            {
                mask |= 1u << v->pad;
                if (newest == nullptr || v->order > newest->order) newest = v.get();
            }
        playingMask = mask;
        if (previewOn.load())
        {
            playPad = -1;
            playPos = previewPos * 1.0;
        }
        else if (newest != nullptr)
        {
            playPad = newest->pad;
            playPos = newest->buf->sourcePosition (newest->pos);
        }
        else
        {
            playPad = -1;
            playPos = -1.0;
        }
    }

    //==============================================================================
    void SamplerProcessor::getStateInformation (MemoryBlock& dest)
    {
        // Kann von jedem Thread kommen (FL speichert z.B. auch beim automatischen Sichern). Während die Datei noch lädt
        // oder fehlt, gilt der festgehaltene Zustand - sonst ginge die Datei verloren.
        ValueTree root;
        {
            const ScopedLock sl (stateLock);
            if (pendingState.isValid())
                root = pendingState.createCopy();
        }
        if (root.isValid())
        {
            root.setProperty ("version", stateVersion, nullptr);
            root.removeChild (root.getChildWithName (params.state.getType()), nullptr);
            root.appendChild (params.copyState(), nullptr);
            if (auto xml = root.createXml())
                copyXmlToBinary (*xml, dest);
            return;
        }

        root = ValueTree ("FHSampler");
        root.setProperty ("version", stateVersion, nullptr);
        root.appendChild (params.copyState(), nullptr);
        const ScopedLock sl (modelLock);
        if (source != nullptr)
        {
            root.setProperty ("file", source->path, nullptr);
            root.setProperty ("bpm", grid.bpm, nullptr);
            root.setProperty ("offset", grid.offset, nullptr);
            root.setProperty ("key", fileKey, nullptr);
            root.setProperty ("mode", (int) sliceMode, nullptr);
            root.setProperty ("selected", selectedPad, nullptr);
            root.setProperty ("stems", stemMask.load(), nullptr);
            for (int i = 0; i < maxPads; ++i)
            {
                const auto& p = pads[(size_t) i];
                ValueTree t ("Pad");
                t.setProperty ("i", i, nullptr);
                t.setProperty ("start", (int64) p.start, nullptr);
                t.setProperty ("end", (int64) p.end, nullptr);
                t.setProperty ("name", p.name, nullptr);
                t.setProperty ("colour", p.colour, nullptr);
                t.setProperty ("level", p.levelDb, nullptr);
                t.setProperty ("filter", p.filter, nullptr);
                t.setProperty ("attack", p.attackMs, nullptr);
                t.setProperty ("release", p.releaseMs, nullptr);
                t.setProperty ("pitch", p.pitch, nullptr);
                t.setProperty ("tempo", p.tempo, nullptr);
                t.setProperty ("reverse", p.reverse, nullptr);
                t.setProperty ("keepTempo", p.keepTempo, nullptr);
                t.setProperty ("note", p.note, nullptr);
                root.appendChild (t, nullptr);
            }
        }
        if (auto xml = root.createXml())
            copyXmlToBinary (*xml, dest);
    }

    void SamplerProcessor::setStateInformation (const void* data, int size)
    {
        auto xml = getXmlFromBinary (data, size);
        if (xml == nullptr)
            return;
        auto root = ValueTree::fromXml (*xml);
        if (! root.hasType ("FHSampler"))
            return;
        auto p = root.getChildWithName (params.state.getType());
        if (p.isValid())
            params.replaceState (p);
        const File file (root.getProperty ("file", "").toString());
        if (root.getProperty ("file", "").toString().isEmpty())
        {
            setPendingState ({});
            return;
        }
        // Gespeichertes sofort festhalten (auch wenn die Datei fehlt): Speichern vor dem Laden verliert nichts
        setPendingState (root);
        if (! file.existsAsFile())
        {
            lastError = "error.missing";
            ++modelVersion;
            return;
        }
        if (loader != nullptr)
            loader->stopThread (10000);
        loading = true;
        loader = std::make_unique<Loader> (*this, file, root);
        loader->startThread();
        ++modelVersion;
    }
}
