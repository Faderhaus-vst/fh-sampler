// FH Sampler - Vergleich der Stem-Trennung (klassisch gegen KI/Demucs) mit bekannten Einzelspuren.
// SDR je Stem (dB, höher = besser) und Rechenzeit.
#include "SamplerStems.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <cstdio>

using namespace juce;
using namespace fhs;

namespace
{
    AudioBuffer<float> readWav (const File& f, double& rate)
    {
        AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<AudioFormatReader> r (fm.createReaderFor (f));
        AudioBuffer<float> b (2, r != nullptr ? (int) r->lengthInSamples : 0);
        if (r != nullptr) { r->read (&b, 0, b.getNumSamples(), 0, true, true); rate = r->sampleRate; }
        return b;
    }

    double sdr (const AudioBuffer<float>& ref, const StemSet& st, const Source& mix, int bit)
    {
        auto est = mixStems (mix, st, bit);
        double num = 0.0, den = 0.0;
        const int n = jmin (ref.getNumSamples(), est->audio.getNumSamples());
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i)
            {
                const double s = ref.getSample (c, i), e = est->audio.getSample (c, i);
                num += s * s; den += (s - e) * (s - e);
            }
        return 10.0 * std::log10 ((num + 1.0e-9) / (den + 1.0e-9));
    }
}

int main (int argc, char** argv)
{
    ScopedJuceInitialiser_GUI gui;
    if (argc < 2) { std::printf ("Aufruf: PbSamplerStemBench <ordner> [modell]\n"); return 2; }
    const File dir (String::fromUTF8 (argv[1]));
    const File model = argc > 2 ? File (String::fromUTF8 (argv[2]))
                                : File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("Faderhaus/Models/ggml-model-htdemucs-4s-f16.bin");
    double rate = 44100.0;
    auto mixAudio = readWav (dir.getChildFile ("mix.wav"), rate);
    auto mix = makeSource (mixAudio, rate, "mix");
    const char* names[4] { "Stimme", "Melodie", "Bass", "Drums" };
    const char* files[4] { "vocals.wav", "other.wav", "bass.wav", "drums.wav" };
    const int bits[4] { stemVoice, stemMelody, stemBass, stemDrums };
    AudioBuffer<float> refs[4];
    for (int k = 0; k < 4; ++k) { double r2; refs[k] = readWav (dir.getChildFile (files[k]), r2); }
    std::printf ("Song: %.1f s, %.0f Hz, %d physische Kerne\n\n", mix->seconds(), rate, SystemStats::getNumPhysicalCpus());

    std::atomic<bool> cancel { false };
    std::atomic<float> prog { 0.0f };
    auto t0 = Time::getMillisecondCounterHiRes();
    auto classic = separateStems (*mix, cancel, prog);
    const double tc = (Time::getMillisecondCounterHiRes() - t0) / 1000.0;

    String err;
    t0 = Time::getMillisecondCounterHiRes();
    const int threads = argc > 3 ? atoi (argv[3]) : 0;
    auto ai = separateStemsAI (*mix, model, cancel, prog, err, threads);
    const double ta = (Time::getMillisecondCounterHiRes() - t0) / 1000.0;
    if (ai == nullptr) { std::printf ("KI-Trennung fehlgeschlagen: %s\n", err.toRawUTF8()); return 1; }

    std::printf ("%-8s  %10s  %10s\n", "Stem", "klassisch", "KI");
    for (int k = 0; k < 4; ++k)
        std::printf ("%-8s  %7.1f dB  %7.1f dB\n", names[k], sdr (refs[k], *classic, *mix, bits[k]), sdr (refs[k], *ai, *mix, bits[k]));
    std::printf ("\nZeit:     %7.1f s   %7.1f s\n", tc, ta);
    return 0;
}
