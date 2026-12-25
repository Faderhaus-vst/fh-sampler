#pragma once

// FH Sampler - KI-Trennung mit Demucs v4 (htdemucs, 4 Stems) über demucs.cpp (MIT, libs/demucs.cpp).
// Absichtlich ohne JUCE und ohne Eigen in der Schnittstelle: diese Datei wird zusammen mit demucs.cpp in einer eigenen
// Bibliothek mit AVX2 übersetzt (Eigen-Typen dürfen nicht zwischen unterschiedlich übersetzten Teilen wandern).

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fhdemucs
{
    constexpr int sampleRate = 44100;   // Demucs rechnet nur mit 44,1 kHz

    struct Result
    {
        // [0] Gesang, [1] Bass, [2] Drums, [3] Rest ("other"); je [Kanal] mit 44,1 kHz
        std::vector<float> stems[4][2];
    };

    /** Trennt Stereo-Audio (44,1 kHz). progress (0..1) wird oft aufgerufen; gibt es false zurück, wird abgebrochen.
        threads: so viele Abschnitte werden parallel gerechnet. Liefert false bei Fehler oder Abbruch. */
    bool separate (const std::string& modelFile, const float* left, const float* right, std::int64_t numSamples,
                   int threads, const std::function<bool (float)>& progress, Result& out, std::string& error);
}
