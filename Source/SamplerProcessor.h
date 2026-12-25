#pragma once

// FH Sampler - Instrument: eine Datei laden, automatisch in 16 oder 32 Pads schneiden, Pads per MIDI spielen
// (Pad 1 = Note 36, chromatisch aufwärts). Tonart und Tempo der Datei werden erkannt (Code aus FH Key Finder) und
// lassen sich korrigieren. Tempo-Sync zum Host und Tonhöhe (KEY/DETUNE/Pad) rechnet ein Hintergrund-Thread fertig
// (Signalsmith Stretch), die Stimmen spielen nur noch ab - keine Latenz, kein Stretch im Audio-Thread.
//
// Threads:
//   Message-Thread  Modell (Datei, Analyse, Raster, Pads), Laden, Editor
//   Lade-Thread     Datei lesen + analysieren, Ergebnis per AsyncUpdater auf den Message-Thread
//   Render-Thread   gleicht ständig "soll" (Modell + Host-Tempo) mit "ist" (gerechnete Pads) ab
//   Audio-Thread    MIDI -> Stimmen; holt gerechnete Pads unter SpinLock, gibt sie über eine Warteschlange frei

#include "SamplerCore.h"
#include "SamplerStems.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>

namespace fhs
{
    class SamplerProcessor : public juce::AudioProcessor,
                             private juce::AsyncUpdater
    {
    public:
        SamplerProcessor();
        ~SamplerProcessor() override;

        //==============================================================================
        void prepareToPlay (double sampleRate, int samplesPerBlock) override;
        void releaseResources() override {}
        bool isBusesLayoutSupported (const BusesLayout&) const override;
        void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
        using AudioProcessor::processBlock;

        juce::AudioProcessorEditor* createEditor() override;
        bool hasEditor() const override                    { return true; }

        const juce::String getName() const override        { return JucePlugin_Name; }
        bool acceptsMidi() const override                  { return true; }
        bool producesMidi() const override                 { return false; }
        bool isMidiEffect() const override                 { return false; }
        double getTailLengthSeconds() const override       { return 0.0; }

        int getNumPrograms() override                      { return 1; }
        int getCurrentProgram() override                   { return 0; }
        void setCurrentProgram (int) override              {}
        const juce::String getProgramName (int) override   { return {}; }
        void changeProgramName (int, const juce::String&) override {}

        void getStateInformation (juce::MemoryBlock&) override;
        void setStateInformation (const void*, int) override;

        juce::AudioProcessorValueTreeState params;

        //==============================================================================
        // Datei (Message-Thread)
        void loadFile (const juce::File&);           // im Hintergrund, danach automatisch geschnitten
        bool loadFileSync (const juce::File&);       // für Tests und Kommandozeile
        void loadSourceSync (SourcePtr);             // für Tests: Puffer statt Datei
        void ejectFile();
        bool isLoading() const                       { return loading.load(); }
        /** Für Tests (Message-Thread): warten, bis das Laden im Hintergrund fertig ist, und das Ergebnis übernehmen. */
        bool waitForLoad (int timeoutMs);
        juce::String getLastError() const            { return lastError; }   // Schlüssel (error.*), leer = ok

        SourcePtr getSource() const                  { return source; }
        const Analysis* getAnalysis() const          { return analysis.get(); }
        bool hasFile() const                         { return source != nullptr && analysis != nullptr; }

        //==============================================================================
        // Raster und Tonart der Datei. Das Raster hängt NUR an der Original-BPM der Datei, nie am Host-Tempo.
        const Grid& getGrid() const                  { return grid; }
        /** Original-BPM setzen (Analyse anpassen). Der Taktanfang wird zum neuen Tempo neu gesucht. */
        void setOriginalBpm (double bpm);
        int getFileKey() const                       { return fileKey; }
        void setFileKey (int key);
        /** Tempo neu suchen im Bereich (liefert den Wert, setzt ihn nicht). */
        double findTempoInRange (double minBpm, double maxBpm) const;

        //==============================================================================
        // Pads (Message-Thread)
        int numPads() const;                          // 16 oder 32 (Parameter "pads")
        const PadSettings& getPad (int i) const      { return pads[(size_t) juce::jlimit (0, maxPads - 1, i)]; }
        void setPad (int i, const PadSettings&);
        juce::String padDisplayName (int i) const;
        int getSelectedPad() const                   { return selectedPad; }
        void setSelectedPad (int i);
        void setPadStart (int i, juce::int64 s);
        void setPadEnd (int i, juce::int64 e);

        /** MIDI-Note, die das Pad spielt (eigene Note oder 36 + Platz). */
        int padNote (int i) const;
        /** Eigene Note setzen (-1 = Note des Platzes). Hat ein anderes Pad diese Note, bekommt es die bisherige. */
        void setPadNote (int i, int note);
        /** Pad auf ein anderes ziehen: tauscht Sound/Schnitt, Name, Farbe, Einstellungen (leeres Ziel = verschieben).
            Die Note des Platzes bleibt am Platz; eine selbst gesetzte Note wandert mit dem Sound. */
        void swapPads (int a, int b);

        //==============================================================================
        // Stems (Stimme, Melodie, Bass, Drums): nach dem Laden im Hintergrund getrennt, wirken auf alle Pads
        bool stemsReady() const                      { return stemSet != nullptr; }
        float stemProgress() const                   { return stemProgressValue.load(); }
        /** Qualität der aktuellen Stems: 0 keine, 1 klassisch (ohne KI), 2 KI (Demucs). */
        int stemQuality() const                      { return stemQualityValue.load(); }
        /** Was gerade läuft: 0 nichts, 1 klassische Trennung, 2 KI-Trennung, 3 KI-Modell laden, 4 aus dem Cache. */
        int stemPhase() const                        { return stemPhaseValue.load(); }
        juce::String getStemError() const            { return stemError; }
        /** Stem-Knopf geklickt: fehlt das KI-Modell, wird es geladen und danach mit KI getrennt. */
        void requestAiStems();
        float modelDownloadProgress() const          { return downloadProgress.load(); }
        bool isDownloadingModel() const              { return downloader != nullptr && ! downloadDone.load(); }
        /** Für Tests: warten, bis die Stems in dieser Qualität da sind. */
        bool waitForStemQuality (int quality, int timeoutMs);
        int getStemMask() const                      { return stemMask.load(); }
        void setStemMask (int mask);
        /** Wellenform der aktuellen Mischung (nullptr = Originaldatei). */
        std::shared_ptr<const WaveSummary> getMixWave() const;
        /** Für Tests: warten, bis die Stems fertig sind. */
        bool waitForStems (int timeoutMs);

        /** Abspielmodus: 0 Halten, 1 One-Shot, 2 Durchlaufen (läuft ab dem Pad weiter durch die Datei, solange gehalten). */
        int playMode() const;

        SliceMode getSliceMode() const               { return sliceMode; }
        void autoSlice (SliceMode);                  // schneidet neu (alle Pads der Bank)

        /** Pad vom Editor aus spielen (Klick auf ein Pad). */
        void triggerPad (int pad, bool on);
        /** Ganze Datei abspielen / anhalten (Knopf im Kopf). */
        void togglePreview();
        bool isPreviewing() const                    { return previewOn.load(); }

        /** Gerechneter Ausschnitt eines Pads (für "Pad als WAV ziehen"); nullptr wenn noch nicht fertig. */
        Rendered::Ptr getRendered (int pad) const;
        /** Warten, bis alle Pads gerechnet sind (Tests). */
        bool waitForRender (int timeoutMs);

        //==============================================================================
        // Für die Anzeige (beliebiger Thread)
        double getHostBpm() const                    { return hostBpm.load(); }
        bool isSynced() const;
        /** Wiedergabeposition in der Datei (Samples) oder -1; pad = spielendes Pad oder -1 (Vorhören). */
        double getPlayPosition (int& pad) const;
        juce::uint32 getPlayingMask() const          { return playingMask.load(); }
        /** Zählt bei jeder Änderung am Modell hoch (Editor zeichnet dann neu). */
        int getModelVersion() const                  { return modelVersion.load(); }

        /** Für Tests: Host-Tempo vorgeben (sonst aus dem Playhead). */
        void setHostBpmForTest (double bpm)          { hostBpm = bpm; testBpm = bpm; wakeRenderer(); }

    private:
        static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
        void handleAsyncUpdate() override;
        void install (SourcePtr, std::shared_ptr<const Analysis>, const juce::ValueTree& restore);
        void changed();
        void publishPadLive (int i);
        void wakeRenderer();
        RenderSpec specFor (int pad) const;          // unter modelLock
        RenderSpec throughSpec() const;              // unter modelLock: ganze Mischung für "Durchlaufen"
        const Source* playSource() const             { return mixSource != nullptr ? mixSource.get() : source.get(); }
        void publishNotes();                         // Note -> Pad für den Audio-Thread
        void normaliseNotes();                       // keine Note doppelt
        void startStems() { startStems (false); }
        bool rebuildMix();                           // Render-Thread: Mischung zur Stem-Maske

        //==============================================================================
        // Modell (Message-Thread schreibt; Render-Thread liest unter modelLock)
        mutable juce::CriticalSection modelLock;
        SourcePtr source, retiredSource;
        std::shared_ptr<const Analysis> analysis;
        Grid grid;
        int fileKey = -1;
        std::array<PadSettings, maxPads> pads;
        int selectedPad = 0;
        SliceMode sliceMode = SliceMode::transients;
        juce::uint32 randomSeed = 1;
        std::atomic<int> modelVersion { 0 };
        juce::String lastError;

        // Zustand, der gespeichert wird, solange das Modell ihn noch nicht abbildet: beim Laden einer Datei (Pfad steht
        // sofort fest, Analyse läuft noch), beim Wiederherstellen eines Projekts (alles Gespeicherte, bis die Datei da
        // ist) und wenn die gespeicherte Datei fehlt (sonst ginge sie beim nächsten Speichern verloren).
        mutable juce::CriticalSection stateLock;
        juce::ValueTree pendingState;
        void setPendingState (const juce::ValueTree&);

        // Stems
        class StemWorker;
        std::unique_ptr<StemWorker> stemWorker;
        StemPtr stemSet;                             // unter modelLock
        std::atomic<int> stemMask { allStems };
        std::atomic<float> stemProgressValue { 0.0f };
        std::atomic<int> stemQualityValue { 0 }, stemPhaseValue { 0 };
        juce::String stemError;
        class ModelDownloader;
        std::unique_ptr<ModelDownloader> downloader;
        std::atomic<bool> downloadDone { false };
        std::atomic<float> downloadProgress { 0.0f };
        void startStems (bool aiOnly);
        SourcePtr mixSource, retiredMix;             // unter modelLock; nullptr = Originaldatei
        int mixMask = allStems;
        std::shared_ptr<const WaveSummary> mixWave;  // unter modelLock

        // Laden
        class Loader;
        std::unique_ptr<Loader> loader;
        std::atomic<bool> loading { false };

        // Rendern
        class Renderer;
        std::unique_ptr<Renderer> renderer;
        mutable juce::SpinLock slotLock;
        std::array<Rendered::Ptr, maxPads> slots;
        Rendered::Ptr throughSlot;                   // ganze (Stem-)Mischung, für "Durchlaufen"
        std::array<std::atomic<int>, 128> noteToPad; // -1 = keins

        // Werte, die der Audio-Thread braucht
        struct PadLive
        {
            std::atomic<float> gain { 1.0f }, filter { 0.0f }, attackMs { 1.0f }, releaseMs { 40.0f };
            std::atomic<juce::int64> start { 0 };
        };
        std::array<PadLive, maxPads> live;
        std::atomic<const Source*> audioSource { nullptr };
        std::atomic<double> hostBpm { 0.0 };
        double testBpm = 0.0;

        // Ereignisse vom Editor (Pad-Klicks)
        juce::SpinLock uiEventLock;
        struct UiEvent { int pad; bool on; int note; };
        std::array<UiEvent, 64> uiEvents {};
        int numUiEvents = 0;
        std::atomic<bool> previewOn { false };
        std::atomic<bool> previewRestart { false };

        // Freigabe gespielter Puffer außerhalb des Audio-Threads
        juce::AbstractFifo releaseFifo { 256 };
        std::array<Rendered::Ptr, 256> releaseQueue;
        void releaseLater (Rendered::Ptr&);          // Audio-Thread
        void drainReleased();                        // Render-Thread

        // Stimmen (nur Audio-Thread)
        struct Voice;
        std::vector<std::unique_ptr<Voice>> voices;
        double previewPos = 0.0;
        double currentRate = 48000.0;
        juce::uint64 noteCounter = 0;
        std::atomic<juce::uint32> playingMask { 0 };
        std::atomic<int> playPad { -1 };
        std::atomic<double> playPos { -1.0 };

        void startVoice (int pad, float velocity, int note);
        void stopNote (int note);
        void renderVoices (juce::AudioBuffer<float>&, int start, int num);

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SamplerProcessor)
    };
}
