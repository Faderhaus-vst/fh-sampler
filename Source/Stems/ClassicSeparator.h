#pragma once

// Gemeinsame Quellentrennung für FH Rebalance und PB Stem EQ (siehe StemSeparator.h).
// Kopie aus FH Rebalance (PB Rebalance/Source/Stems) fuer FH Sampler - dort kanonisch, hier unveraendert.

#include "StemSeparator.h"
#include <juce_dsp/juce_dsp.h>
#include <atomic>
#include <memory>
#include <vector>

namespace stems
{
    /** Klassische Trennung ohne KI-Modell, ganz mit weichen Masken auf einer STFT (Hann, 4-fache Überlappung).

        Je Rahmen und Bin entstehen vier Gewichte, die sich zu genau 1 addieren (Zerlegung, keine Schätzung):
          1. HPSS: Median über die Zeit (±4 Rahmen) = harmonisch (gehaltene Töne), Median über die Frequenz
             (±8 Bins) = perkussiv (Anschläge). Weiche Maske H²/(H²+P²).
          2. Perkussiv -> Drums.
          3. Harmonisch unter der Bass-Grenze (weicher Übergang 4. Ordnung) -> Bass.
          4. Harmonisch darüber -> Gesang mit dem Gewicht "Mitte × Stimmbereich × Grundton-Kamm", sonst Rest.
             Mitte: Ähnlichkeit von links und rechts (gleiche Phase, gleicher Pegel = 1). Stimmbereich: weiche
             Formant-Region 100 Hz .. 10 kHz. Grundton-Kamm: der stärkste Grundton (80 .. 1000 Hz) im harmonischen,
             mittigen Anteil; Bins auf seinen Obertönen zählen mehr zum Gesang, dazwischen mehr zum Rest - je nach
             Sicherheit der Grundton-Schätzung.
          5. Schärfe: alle Gewichte hoch e (0,6 .. 3), neu normiert. Danach Glättung über Zeit und Frequenz
             (linear, die Summe bleibt 1) gegen "zwitschernde" Masken.
        Die Masken gelten für beide Kanäle gleich - das Stereobild jedes Stems bleibt erhalten.

        Gesang, Bass und Drums werden per Rück-FFT erzeugt, der Rest ist "verzögerter Eingang minus die drei" -
        damit ist die Summe der Stems bis auf Float-Rundung exakt der verzögerte Eingang.

        Latenz = FFT-Größe - 1 + 4 Rahmen Vorschau (Zeit-Median braucht Zukunft): 4095 Samples bei 44,1/48 kHz
        (FFT 2048, Sprung 512), doppelt bei 88,2/96 kHz. */
    class ClassicSeparator : public Separator
    {
    public:
        static constexpr int overlap = 4;
        static constexpr int lookFrames = 4;                 // Rahmen Vorschau (und Rückschau) für den Zeit-Median
        static constexpr int slots = 2 * lookFrames + 1;
        static constexpr int freqMedianHalf = 8;              // Bins links/rechts für den Frequenz-Median

        void prepare (double sampleRate, int maxBlockSize, int numChannels) override;
        void reset() override;
        int getLatency() const override { return latency; }
        void process (const float* const* input, int numChannels, int numSamples,
                      float* const* const* stemOut, float* const* delayedOut, const Options&) override;

        static int fftSizeFor (double sampleRate);
        int getFftSize() const noexcept { return fftSize; }

        /** Letzte Grundton-Schätzung (Hz, 0 = keine) und ihre Sicherheit 0..1 - für Anzeige und Tests. */
        std::atomic<float> pitchHz { 0.0f }, pitchConfidence { 0.0f };

    private:
        void runFrame (const Options&);
        void computeMasks (int centreSlot, const Options&);
        float estimatePitch (const float* harmonicCentre, float& confidence);

        double sampleRate = 48000.0;
        int channels = 2, fftSize = 2048, hop = 512, bins = 1025, latency = 0;
        std::unique_ptr<juce::dsp::FFT> fft;
        std::vector<float> window;
        float olaScale = 1.0f;

        // Ringpuffer im Zeitbereich (Größe Zweierpotenz)
        int ringSize = 0, ringMask = 0;
        long long now = 0;                                   // absolute Sample-Nummer des nächsten Eingangs
        int sinceFrame = 0;
        long long framesDone = 0;
        std::array<std::vector<float>, 2> inRing;
        std::array<std::array<std::vector<float>, 2>, 3> accum;   // Gesang, Bass, Drums je Kanal

        // Spektren der letzten Rahmen (JUCE-Format: re/im verschränkt) und ihr Betrag
        std::array<std::array<std::vector<float>, 2>, slots> spec;
        std::array<std::vector<float>, slots> mag;

        // Arbeitsspeicher
        std::vector<float> work, harm, perc, centre, binHz, lowW, bandW, comb, hc, whitened, scratch;
        std::array<std::vector<float>, numStems> mask, maskSmooth;
        float confSmooth = 0.0f;
        bool masksFresh = true;
    };
}
