#pragma once

// FH Sampler - KI-Modell für die Stems (Demucs v4 htdemucs, 4 Stems, f16, für demucs.cpp) und Zwischenspeicher.
//
//   Modell   %APPDATA%\Faderhaus\Models\ggml-model-htdemucs-4s-f16.bin, beim ersten Bedarf von Hugging Face geladen
//            (feste Revision und SHA-256 wie bei NeuralNote: eine geänderte Datei wird nicht übernommen).
//   Cache    %APPDATA%\Faderhaus\FH Sampler\Stems\<schlüssel>.flac: Gesang, Bass, Drums (6 Kanäle) je Datei, damit beim
//            Öffnen eines Projekts nicht neu gerechnet wird. Höchstens maxCacheBytes, älteste zuerst gelöscht.
//   Für Tests: FH_SAMPLER_MODEL_DIR und FH_SAMPLER_CACHE_DIR ersetzen die Ordner.

#include "SamplerStems.h"
#include <atomic>

namespace fhs::ai
{
    constexpr const char* modelName = "ggml-model-htdemucs-4s-f16.bin";
    constexpr juce::int64 modelBytes = 83994361;
    constexpr const char* modelSha256 = "72b17c42d308982ddb5069bc3bf48b81a5aac4cb6516e4366c0fa7cef6df0064";
    constexpr const char* modelUrl = "https://huggingface.co/datasets/Retrobear/demucs.cpp/resolve/"
                                     "8f58ac0491bbea657275bcd3e38af1ab3a27bfc9/ggml-model-htdemucs-4s-f16.bin";
    constexpr juce::int64 maxCacheBytes = (juce::int64) 3 * 1024 * 1024 * 1024;   // 3 GB

    /** Für Tests: Ordner ersetzen (leer = Standard) und die automatische KI-Trennung nach dem Laden abschalten. */
    void setTestDirs (const juce::File& modelDir, const juce::File& cacheDir);
    void setAutoAi (bool);
    bool autoAi();

    juce::File modelFile();
    /** Modell vorhanden (Größe stimmt; die Prüfsumme wird beim Laden aus dem Netz geprüft). */
    bool modelInstalled();

    /** Lädt das Modell (blockierend, Hintergrund-Thread) nach modelFile(). url: für Tests ersetzbar. */
    bool downloadModel (std::atomic<float>& progress, const std::atomic<bool>& cancel, juce::String& error,
                        const juce::String& url = modelUrl);

    /** SHA-256 einer Datei als Hex. */
    juce::String sha256Of (const juce::File&);

    juce::File cacheDir();
    /** Schlüssel aus Pfad, Größe, Änderungszeit der Datei und Modell; leer, wenn die Quelle keine Datei hat. */
    juce::String cacheKey (const Source&);
    StemPtr loadCache (const juce::String& key, const Source&);
    void saveCache (const juce::String& key, const StemSet&, double sampleRate);
    void trimCache (juce::int64 maxBytes = maxCacheBytes);
}
