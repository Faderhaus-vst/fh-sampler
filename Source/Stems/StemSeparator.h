#pragma once

// Gemeinsame Quellentrennung für FH Rebalance und PB Stem EQ.
// Kopie aus FH Rebalance (PB Rebalance/Source/Stems) fuer FH Sampler - dort kanonisch, hier unveraendert.
//
// Die Schnittstelle ist bewusst schmal: Audio rein, vier Stems raus, Latenz. Damit lässt sich die klassische
// Trennung (ClassicSeparator, ohne KI-Modell) später durch ein Modell ersetzen, ohne die Plugins anzufassen.

#include <array>

namespace stems
{
    enum Stem { vocals = 0, bass = 1, drums = 2, rest = 3, numStems = 4 };

    /** Hinweise an die Trennung. Ein Modell darf sie ignorieren. */
    struct Options
    {
        float sharpness = 0.5f;    // 0 = weiche Masken (wenig Artefakte, mehr Übersprechen) .. 1 = harte Masken
        float bassHz = 150.0f;     // obere Grenze des Bass-Stems (weicher Übergang, ca. eine Oktave)
    };

    /** Quellentrennung im fertigen Mix: Gesang, Bass, Drums, Rest.

        Vertrag (gilt für jede Umsetzung, die Messtests prüfen ihn):
          - process() schreibt vier Stems, jeder mit numChannels Kanälen und numSamples Samples.
          - Die Summe der vier Stems ist der um getLatency() Samples verzögerte Eingang (bis auf Rundung, < -120 dB).
          - delayed() liefert genau diesen verzögerten Eingang (für Neutralstellung ohne jede Rundung).
          - Echtzeitfest: keine Speicheranforderung in process(), maxBlockSize aus prepare() wird eingehalten. */
    class Separator
    {
    public:
        virtual ~Separator() = default;

        virtual void prepare (double sampleRate, int maxBlockSize, int numChannels) = 0;
        virtual void reset() = 0;
        virtual int getLatency() const = 0;

        /** input[ch][i]; stemOut[stem][ch][i]; delayedOut[ch][i] = Eingang vor getLatency() Samples. */
        virtual void process (const float* const* input, int numChannels, int numSamples,
                              float* const* const* stemOut, float* const* delayedOut, const Options&) = 0;
    };
}
