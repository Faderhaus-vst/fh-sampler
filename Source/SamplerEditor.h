#pragma once

// Editor von FH Sampler nach dem freigegebenen Entwurf (Entwurf/FH-Sampler-Entwurf.dc.html):
// 1200 x 780 Design-Pixel, frei skalierbar mit festem Seitenverhältnis, Hell/Dunkel nach Windows.
//
//   Kopf       FH Sampler, Abspielen, Dateiname + Auswerfen/Laden, "Tonart · BPM · Länge" (öffnet Analyse anpassen),
//              Stems (0.1: aus), Halten/One-Shot, Poly/Mono, KEY/DETUNE, Projekttempo + Sync
//   Übersicht  ganze Datei, Pad-Marken, Sichtfenster (ziehen)
//   Wellenform frequenzgefärbt, Taktraster mit Taktnummern (Original-BPM der Datei!), aktueller Takt, gespielter
//              Teil abgedunkelt, Playhead, Schnitt-Linien ziehen (Strg = auf den nächsten Takt), Mausrad = Zoom
//   Pad-Leiste Name, Farbe, Pegel/Filter/Attack/Release, Tonhöhe, Tempo, Rückwärts, Tempo halten
//   Werkzeuge  automatisch schneiden, 16/32, Pad als WAV ziehen
//   Pads       8 Spalten, 2 oder 4 Reihen

#include "SamplerProcessor.h"

namespace fhs
{
    class SamplerEditor : public juce::AudioProcessorEditor,
                          public juce::FileDragAndDropTarget,
                          public juce::DragAndDropContainer,
                          private juce::Timer,
                          private juce::ChangeListener
    {
    public:
        static constexpr int logicalW = 1200, logicalH = 780;

        explicit SamplerEditor (SamplerProcessor&);
        ~SamplerEditor() override;

        void paint (juce::Graphics&) override;
        void resized() override;

        bool isInterestedInFileDrag (const juce::StringArray&) override;
        void filesDropped (const juce::StringArray&, int, int) override;

        class Content;

        // Für Tests (Pflichtpunkte): Wellenform-Komponente, Sample -> x darin, angezeigte Taktanfänge (Samples)
        juce::Component& getWaveComponent();
        float waveXForSample (double sample) const;
        juce::Array<double> visibleBarStarts() const;
        void showWholeFile();
        juce::Component& getPadGridComponent();
        juce::Point<float> padCentre (int pad) const;

    private:
        void timerCallback() override;
        void changeListenerCallback (juce::ChangeBroadcaster*) override;

        SamplerProcessor& processor;
        std::unique_ptr<Content> content;
        juce::TooltipWindow tooltips { this, 600 };
    };
}
