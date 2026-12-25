#pragma once

// FH Sampler - Kern ohne Editor und ohne Plugin-Format (der Messtest prüft ihn direkt):
//
//   Grid           Taktraster der DATEI: Original-BPM (erkannt oder in "Analyse anpassen" korrigiert) und Taktanfang,
//                  gerechnet in Samples der Originaldatei. Das Projekttempo (Host) kommt hier NIE vor - ändert man es,
//                  bleiben die Takte im Sample, wo sie sind (Tempo-Sync wirkt nur beim Abspielen, siehe renderPad).
//   analyseAudio   Tonart (KeyAnalyzer aus FH Key Finder), Tempo mit Suchbereich, Taktanfang, Transienten,
//                  Wellenform-Übersicht mit Frequenzfarbe (6 Bänder).
//   autoSlice      Automatisch schneiden: Transienten, Raster, Fundstücke, Zufall.
//   renderPad      Ausschnitt eines Pads fertig rechnen: rückwärts, Tempo (Sync + Pad-Tempo), Tonhöhe (KEY, DETUNE,
//                  Pad). "Tempo halten" an: Time-Stretch/Pitch mit Signalsmith Stretch (MIT); aus: Varispeed.

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <memory>
#include <vector>

namespace fhs
{
    constexpr int maxPads = 32;
    constexpr int firstNote = 36;          // Pad 1 = MIDI-Note 36 (in FL Studio "C3"), dann chromatisch aufwärts
    constexpr int numColours = 8;
    constexpr int numBands = 6;            // Farbbänder der Wellenform: tief (rot) .. hoch (blau)

    /** Notenname wie in FL Studio (Note 60 = C5, also 36 = C3). */
    juce::String noteName (int midiNote);

    //==============================================================================
    /** Taktraster der Datei, nur in Sample-Zeit der Originaldatei. */
    struct Grid
    {
        double bpm = 120.0;            // Original-BPM der Datei (nicht das Projekttempo!)
        double sampleRate = 44100.0;   // Rate der Datei
        double offset = 0.0;           // erster Taktanfang (Samples)
        int beatsPerBar = 4;

        bool valid() const                     { return bpm > 1.0 && sampleRate > 0.0; }
        double beatLength() const              { return 60.0 / bpm * sampleRate; }
        double barLength() const               { return beatLength() * beatsPerBar; }
        /** Anfang von Takt index (0 = erster Takt ab offset; negativ = davor). */
        double barStart (int index) const      { return offset + index * barLength(); }
        /** Index des Takts, in dem das Sample liegt. */
        int barIndexAt (double sample) const   { return (int) std::floor ((sample - offset) / barLength()); }
        /** Nächster Taktanfang (Strg beim Ziehen einer Schnitt-Linie). */
        double nearestBar (double sample) const { return barStart ((int) std::lround ((sample - offset) / barLength())); }
        double nearestBeat (double sample) const
        {
            return offset + std::round ((sample - offset) / beatLength()) * beatLength();
        }
    };

    /** Ziel einer gezogenen Schnitt-Linie: mit Strg auf den nächsten Takt, sonst frei; immer in [lo, hi]. */
    juce::int64 dragTarget (double sample, bool snapToBar, const Grid&, juce::int64 lo, juce::int64 hi);

    //==============================================================================
    /** Die geladene Datei (unveränderlich, von mehreren Threads gelesen). */
    struct Source
    {
        juce::AudioBuffer<float> audio;   // immer 2 Kanäle
        double sampleRate = 44100.0;
        juce::String path, name;
        juce::int64 length() const        { return audio.getNumSamples(); }
        double seconds() const            { return length() / sampleRate; }
    };
    using SourcePtr = std::shared_ptr<const Source>;

    /** Datei lesen (WAV, AIFF, FLAC, OGG, MP3). Mono wird auf beide Kanäle gelegt. */
    SourcePtr readAudioFile (const juce::File&, juce::String& error);
    /** Für Tests: Puffer als Quelle. */
    SourcePtr makeSource (const juce::AudioBuffer<float>&, double sampleRate, const juce::String& name);

    //==============================================================================
    /** Wellenform-Übersicht: je Block Min/Max und Farbband (Schwerpunkt des Spektrums, log). */
    struct WaveSummary
    {
        static constexpr int blockSize = 256;
        std::vector<float> lo, hi;            // Min/Max (Mono-Summe)
        std::vector<float> centroid;          // 0..1 (0 = tief/rot, 1 = hoch/blau)
        std::vector<float> energy;            // RMS je Block (Gewicht für die Farbe beim Zusammenfassen)
        int numBlocks() const                 { return (int) lo.size(); }
    };

    struct KeyOption
    {
        int key = -1;                         // keyfind: 0..11 Dur, 12..23 Moll
        float probability = 0.0f;
        int role = 0;                         // 0 = erkannt, 1 = Paralleltonart, 2 = weitere
    };

    struct Analysis
    {
        double bpm = 120.0;                   // erkannte Original-BPM
        float bpmConfidence = 0.0f;
        double offset = 0.0;                  // erster Taktanfang (Samples)
        int key = -1;
        float keyConfidence = 0.0f;
        std::vector<KeyOption> keyOptions;    // erkannt, Paralleltonart, nächstbeste
        std::vector<juce::int64> onsets;      // Transienten (Samples), zeitlich sortiert
        std::vector<float> onsetStrength;
        std::vector<float> envelope;          // Onset-Hüllkurve (Spektralfluss), ein Wert je envelopeHop Samples
        std::vector<float> lowEnvelope;       // dasselbe nur unter 250 Hz (Kick/Bass: entscheidet Schlag gegen Offbeat)
        int envelopeHop = 256;
        double sampleRate = 44100.0;
        juce::int64 length = 0;
        WaveSummary wave;
    };

    /** Komplette Analyse einer Datei (Hintergrund-Thread, ~1 s für einen 3-Minuten-Song). */
    Analysis analyseAudio (const Source&);

    /** Tempo neu suchen, nur im Bereich minBpm..maxBpm (Dialog "Analyse anpassen"). */
    double searchTempo (const Analysis&, double minBpm, double maxBpm, float* confidence = nullptr);

    /** Taktanfang zu einem Tempo: erster kräftiger Einsatz, auf dem das Schlagraster am besten sitzt. */
    double findBarOffset (const Analysis&, double bpm);

    juce::String keyName (int key);          // "Em", "G", "F#m" ...

    //==============================================================================
    enum class SliceMode { transients = 0, grid, finds, random };

    struct Slice { juce::int64 start = 0, end = 0; };

    /** count Ausschnitte automatisch. seed: für Zufall (jeder Klick neu). */
    std::vector<Slice> autoSlice (SliceMode, int count, const Analysis&, const Grid&, juce::uint32 seed);

    //==============================================================================
    /** Einstellungen eines Pads. Bereich in Samples der Originaldatei. */
    struct PadSettings
    {
        juce::int64 start = 0, end = 0;
        juce::String name;                    // leer = automatisch (Takt.Schlag)
        int colour = 0;
        float levelDb = 0.0f;                 // -60 .. +6 (-60 = stumm)
        float filter = 0.0f;                  // -1 .. +1: links Tiefpass, rechts Hochpass, Mitte aus
        float attackMs = 1.0f;                // 0 .. 2000
        float releaseMs = 40.0f;              // 1 .. 5000
        int pitch = 0;                        // Halbtöne -24 .. +24
        float tempo = 0.0f;                   // Prozent -50 .. +100 (zusätzlich zum Sync)
        bool reverse = false;
        bool keepTempo = true;                // an: Stretch (Tonhöhe und Tempo getrennt); aus: Varispeed
        int note = -1;                        // eigene MIDI-Note (Rechtsklick); -1 = Note des Platzes (36 + Platz)

        juce::int64 length() const            { return juce::jmax<juce::int64> (0, end - start); }
    };

    /** Filter-Knopf -> Grenzfrequenz (Hz). lowpass = true links der Mitte. */
    float filterCutoff (float knob, bool& lowpass, bool& active);

    /** Wie ein Pad gerechnet wird - ändert sich etwas davon, wird neu gerechnet. */
    struct RenderSpec
    {
        const Source* source = nullptr;
        juce::int64 start = 0, end = 0;
        bool reverse = false, keepTempo = true;
        double speed = 1.0;                   // Abspieltempo (2 = doppelt so schnell, Ergebnis halb so lang)
        double semitones = 0.0;               // Transposition gesamt (KEY + DETUNE + Pad)

        bool operator== (const RenderSpec& o) const
        {
            return source == o.source && start == o.start && end == o.end && reverse == o.reverse && keepTempo == o.keepTempo
                && std::abs (speed - o.speed) < 1.0e-6 && std::abs (semitones - o.semitones) < 1.0e-6;
        }
        bool operator!= (const RenderSpec& o) const { return ! operator== (o); }
    };

    /** Fertig gerechneter Pad-Ausschnitt (Rate der Datei). Abspielposition -> Stelle in der Datei über spec. */
    struct Rendered : juce::ReferenceCountedObject
    {
        using Ptr = juce::ReferenceCountedObjectPtr<Rendered>;
        RenderSpec spec;
        SourcePtr keepAlive;
        juce::AudioBuffer<float> audio;
        const juce::AudioBuffer<float>* external = nullptr;   // unverändert ganze Datei: kein Kopieren (Durchlaufen)
        double sampleRate = 44100.0;

        const juce::AudioBuffer<float>& samples() const { return external != nullptr ? *external : audio; }

        /** Stelle in der Originaldatei zur Position im gerechneten Puffer. */
        double sourcePosition (double renderPos) const
        {
            const double len = juce::jmax (1, samples().getNumSamples());
            const double f = juce::jlimit (0.0, 1.0, renderPos / len);
            const double span = (double) (spec.end - spec.start);
            return spec.reverse ? (double) spec.end - f * span : (double) spec.start + f * span;
        }
    };

    /** Ausschnitt rechnen (Hintergrund-Thread). */
    Rendered::Ptr renderPad (const SourcePtr&, const RenderSpec&);

    /** Automatischer Pad-Name: Takt.Schlag des Anfangs ("3.2"). */
    juce::String positionName (juce::int64 start, const Grid&);
}
