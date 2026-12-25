#pragma once

// Tonart-Erkennung aus Audio - unverändert übernommen aus FH Key Finder (PB Key Finder/Source/KeyAnalyzer.*).
// FH Sampler nutzt davon nur die Tonart; Tempo und Taktanfang schätzt SamplerAnalysis selbst (mit Suchbereich).
//
// Ablauf:
//   1. Mono-Signal mit FIR-Tiefpass auf ~11-12 kHz heruntergetastet (Faktor ganzzahlig, aus der Host-Rate).
//   2. STFT 8192 / Hop 2048 (~0,7 s Fenster, ~1,4 Hz je Bin): Spektralspitzen 50 Hz .. 2,1 kHz mit parabolischer
//      Interpolation -> feines Tonhöhen-Histogramm mit 20 Bins je Halbton (5 Cent), je Frame gespeichert.
//   3. Stimmung: Kreismittel des Histogramms über die Halbton-Periode, dann Mean-Shift (Gauß, 10 Cent) zum
//      Gipfel - die reinen Obertöne (5. Teilton -14 Cent, 7. -31 Cent) ziehen sonst das Mittel nach unten.
//   4. Chroma (12 Tonklassen) mit der Stimmung verschoben, korreliert (Pearson) mit 24 Tonartprofilen:
//      Mittel aus Krumhansl-Kessler und Temperley (Kostka-Payne), um die Obertöne erweitert (Gómez 2006),
//      weil Audio-Chroma die Obertöne jeder Note mitzählt.
//   5. Zeitleiste: Blöcke zu 2 s, Fenster 14 s, Viterbi über 24 Tonarten mit Wechselstrafe -> Modulationen.
//   6. Tempo: Onset-Hüllkurve (Spektralfluss, ~10 ms) -> Autokorrelation 60..200 BPM.
//
// Gespeichert werden nur Merkmale (Frames), nicht das Audio: 10 Minuten sind ~3500 Frames.

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <deque>
#include <vector>

namespace keyfind
{
    constexpr int numKeys = 24;          // 0..11 Dur (Grundton C..B), 12..23 Moll
    constexpr int binsPerSemitone = 20;  // 5 Cent
    constexpr int fineBins = 12 * binsPerSemitone;

    //==============================================================================
    // Tonarten

    inline int tonicOf (int key)          { return ((key % 12) + 12) % 12; }
    inline bool isMinor (int key)         { return key >= 12; }
    inline int makeKey (int tonic, bool minor) { return ((tonic % 12) + 12) % 12 + (minor ? 12 : 0); }
    /** Paralleltonart mit gleichen Vorzeichen: a-Moll <-> C-Dur. */
    inline int relativeKey (int key)      { return isMinor (key) ? makeKey (tonicOf (key) + 3, false) : makeKey (tonicOf (key) + 9, true); }
    /** Grundton der Dur-Tonart mit gleichen Vorzeichen. */
    inline int majorTonicOf (int key)     { return isMinor (key) ? tonicOf (tonicOf (key) + 3) : tonicOf (key); }

    /** Camelot-Rad: C-Dur = 8B, a-Moll = 8A, je Quinte +1. */
    inline int camelotNumber (int key)    { return ((7 * majorTonicOf (key)) % 12 + 7) % 12 + 1; }
    inline juce::String camelot (int key) { return juce::String (camelotNumber (key)) + (isMinor (key) ? "A" : "B"); }

    /** Open Key (Traktor): C-Dur = 1d, a-Moll = 1m, je Quinte +1. */
    inline int openKeyNumber (int key)    { return (7 * majorTonicOf (key)) % 12 + 1; }
    inline juce::String openKey (int key) { return juce::String (openKeyNumber (key)) + (isMinor (key) ? "m" : "d"); }

    /** Tonklassen der Tonleiter (Dur bzw. natürliches Moll), beginnend beim Grundton. */
    inline std::array<int, 7> scaleOf (int key)
    {
        static constexpr int major[] { 0, 2, 4, 5, 7, 9, 11 }, minor[] { 0, 2, 3, 5, 7, 8, 10 };
        std::array<int, 7> s {};
        for (int i = 0; i < 7; ++i)
            s[(size_t) i] = tonicOf (tonicOf (key) + (isMinor (key) ? minor[i] : major[i]));
        return s;
    }

    /** Tonart mit b-Vorzeichen (F, B♭, E♭, A♭, D♭ und ihre Mollparallelen) - für die Schreibweise der Noten. */
    inline bool usesFlats (int key)
    {
        const int m = majorTonicOf (key);
        return m == 5 || m == 10 || m == 3 || m == 8 || m == 1;
    }

    //==============================================================================
    struct Candidate
    {
        int key = -1;
        float correlation = 0.0f, probability = 0.0f;
    };

    struct Segment
    {
        double start = 0.0, end = 0.0;   // Sekunden auf der Aufnahme-Zeitachse
        int key = -1;
    };

    struct Result
    {
        bool valid = false;
        int key = -1;
        float confidence = 0.0f;                   // Wahrscheinlichkeit der besten Tonart 0..1
        std::array<float, numKeys> correlation {}; // Pearson -1..1
        std::array<float, numKeys> probability {}; // Softmax, Summe 1
        std::array<float, 12> chroma {};           // Energie je Tonklasse (C..B), Maximum 1
        float tuningCents = 0.0f;                  // Abweichung vom A440-Raster, -50..+50
        float tuningStrength = 0.0f;               // 0..1 (wie eindeutig die Stimmung ist)
        float bpm = 0.0f, bpmConfidence = 0.0f;    // 0 = kein Tempo
        double rangeStart = 0.0, rangeEnd = 0.0;   // ausgewerteter Abschnitt (Aufnahme-Zeitachse, s)
        double seconds = 0.0;                      // davon mit Signal
        std::vector<Segment> timeline;

        float referenceA4() const                  { return 440.0f * std::pow (2.0f, tuningCents / 1200.0f); }
        /** Die besten n Tonarten absteigend. */
        std::vector<Candidate> top (int n) const;
    };

    /** Tonartprofile (Dur/Moll ab Grundton, um Obertöne erweitert) - für Tests und Anzeige. */
    const std::array<float, 12>& profile (bool minor);

    /** Pearson-Korrelation einer Chroma mit allen 24 Tonarten. */
    std::array<float, numKeys> correlate (const std::array<float, 12>& chroma);

    //==============================================================================
    /** Merkmale sammeln und auswerten. Nicht threadsicher (läuft im Analyse-Thread der KeyEngine). */
    class KeyAnalyzer
    {
    public:
        static constexpr int fftOrder = 13, fftSize = 1 << fftOrder, hop = 2048;
        static constexpr int onsetOrder = 9, onsetSize = 1 << onsetOrder, onsetHop = 128;
        static constexpr double blockSeconds = 2.0;    // Zeitleiste
        static constexpr int windowBlocks = 3;         // +- Blöcke je Fenster (7 x 2 s = 14 s)

        KeyAnalyzer();

        /** hostRate: Rate der gelieferten Samples. maxSeconds: so viel Aufnahme bleibt (ältere fällt heraus). */
        void prepare (double hostRate, double maxSeconds);
        void reset();
        void setMaxSeconds (double s)            { maxSeconds = s; trim(); }

        void push (const float* mono, int numSamples);

        /** Tonart über die letzten rangeSeconds der Aufnahme (<= 0: alles). */
        Result analyse (double rangeSeconds) const;

        double capturedSeconds() const           { return (double) decimatedCount / rate; }
        double analysisRate() const              { return rate; }
        long long framesProduced() const         { return frameCounter; }

    private:
        struct Frame
        {
            std::array<float, fineBins> fine {};
            float weight = 0.0f;
            double time = 0.0;
        };

        void pushDecimated (float x);
        void processFrame();
        void processOnset();
        void trim();
        static std::array<float, 12> toChroma (const std::array<double, fineBins>& fine, double offsetBins);
        void estimateTempo (Result&, double from) const;
        void buildTimeline (Result&, double from, double offsetBins) const;

        double hostRate = 48000.0, rate = 12000.0, maxSeconds = 600.0;
        int factor = 4;

        std::vector<float> fir, firHistory;    // doppelt so lang wie fir (zusammenhängendes Lesen)
        int firPos = 0, phase = 0;

        std::vector<float> ring, onsetRing;
        int ringPos = 0, onsetPos = 0, sinceHop = 0, sinceOnsetHop = 0;
        long long decimatedCount = 0, frameCounter = 0;

        juce::dsp::FFT fft { fftOrder }, onsetFft { onsetOrder };
        std::vector<float> window, onsetWindow, work, onsetWork, prevOnset;

        std::deque<Frame> frames;
        std::deque<float> onsets;
        double onsetStart = 0.0;   // Zeit des ersten gespeicherten Onset-Werts
    };
}
