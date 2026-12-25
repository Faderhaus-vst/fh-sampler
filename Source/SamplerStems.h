#pragma once

// FH Sampler - Stems (Stimme, Melodie, Bass, Drums): die Datei wird nach dem Laden im Hintergrund getrennt.
// 0.2 nutzt die klassische Trennung aus FH Rebalance (Stems/ClassicSeparator, ohne KI-Modell); ein Modell (z.B. Demucs)
// kann später hinter derselben Schnittstelle stecken. Gespeichert werden Gesang, Bass und Drums als 16 Bit (Speicher);
// "Melodie" ist alles andere: Original minus die drei - die Summe aller vier ist damit genau die Datei.

#include "SamplerCore.h"
#include <atomic>

namespace fhs
{
    enum StemBit { stemVoice = 1, stemMelody = 2, stemBass = 4, stemDrums = 8, allStems = 15 };

    struct StemSet
    {
        static constexpr float scale = 16383.0f;     // 16 Bit, Spielraum bis +-2
        juce::int64 length = 0;
        std::array<std::array<std::vector<juce::int16>, 2>, 3> data;   // [Gesang, Bass, Drums][Kanal]
        float get (int stem, int ch, juce::int64 i) const { return data[(size_t) stem][(size_t) ch][(size_t) i] * (1.0f / scale); }
    };
    using StemPtr = std::shared_ptr<const StemSet>;

    /** Trennt die ganze Datei (Hintergrund-Thread). progress 0..1; cancel bricht ab (Ergebnis dann nullptr). */
    StemPtr separateStems (const Source&, const std::atomic<bool>& cancel, std::atomic<float>& progress);

    /** KI-Trennung (Demucs v4 htdemucs über demucs.cpp, Modell als Datei). Rechnet intern mit 44,1 kHz (Umrechnung hin
        und zurück). threads <= 0: Anzahl der physischen Kerne. Liefert nullptr bei Abbruch oder Fehler (error). */
    StemPtr separateStemsAI (const Source&, const juce::File& modelFile, const std::atomic<bool>& cancel,
                             std::atomic<float>& progress, juce::String& error, int threads = 0);

    /** Kann dieser Rechner die KI-Trennung (AVX2)? */
    bool aiStemsSupported();

    /** Mischung der eingeschalteten Stems als neue Quelle (gleiche Länge, Rate, Name). mask = StemBit-Bits. */
    SourcePtr mixStems (const Source&, const StemSet&, int mask);

    /** Min/Max je Block für die Anzeige der Mischung (Farbe wie in der Analyse der Originaldatei). */
    WaveSummary summariseMix (const Source& mix, const WaveSummary& original);
}
