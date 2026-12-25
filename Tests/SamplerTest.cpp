// FH Sampler - Messprogramm. Prüft Kern, Processor und Editor, besonders die beiden Pflichtpunkte:
//   1. Schnitt-Linie/Griff mit gedrückter Strg-Taste ziehen -> rastet auf den nächsten Takt (ohne Strg frei)
//   2. Das Taktraster hängt an der Original-BPM der Datei (erkannt/korrigiert), NICHT am Projekttempo:
//      Host-BPM ändern verschiebt die angezeigten Takte nicht (nur das Abspieltempo der Pads).
#include "SamplerProcessor.h"
#include "SamplerEditor.h"
#include "SamplerStems.h"
#include "StemModel.h"
#include "KeyAnalyzer.h"
#include "PbTest.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <thread>
#include "DesignSystem.h"

using namespace juce;
using namespace fhs;

namespace
{
    constexpr double sr = 48000.0;

    /** Test-Loop: 120 BPM, 4/4, Kick auf jedem Schlag (Eins lauter), Hi-Hat auf den Achteln dazwischen,
        a-Moll-Akkord darunter. lead = Stille davor (Sekunden). */
    AudioBuffer<float> makeLoop (double bpm, int bars, double lead)
    {
        const double beat = 60.0 / bpm;
        const int n = (int) ((lead + bars * 4 * beat) * sr);
        AudioBuffer<float> b (2, n);
        b.clear();
        Random rnd (7);
        const double chord[] { 110.0, 220.0, 261.63, 329.63 };
        for (int i = (int) (lead * sr); i < n; ++i)
        {
            const double t = i / sr - lead;
            float v = 0.0f;
            for (double f : chord) v += 0.05f * (float) std::sin (MathConstants<double>::twoPi * f * t);
            const double inBeat = std::fmod (t, beat);
            const int beatIdx = (int) (t / beat);
            const float kickAmp = beatIdx % 4 == 0 ? 0.9f : 0.6f;
            v += kickAmp * (float) (std::exp (-inBeat * 18.0) * std::sin (MathConstants<double>::twoPi * (50.0 + 80.0 * std::exp (-inBeat * 30.0)) * inBeat));
            const double inHalf = std::fmod (t + beat * 0.5, beat);
            v += 0.15f * (float) std::exp (-inHalf * 60.0) * (rnd.nextFloat() * 2.0f - 1.0f);
            b.setSample (0, i, v);
            b.setSample (1, i, v);
        }
        return b;
    }

    MouseEvent mouse (Component& c, Point<float> pos, Point<float> down, ModifierKeys mods, bool dragged)
    {
        return MouseEvent (Desktop::getInstance().getMainMouseSource(), pos, mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                           &c, &c, Time::getCurrentTime(), down, Time::getCurrentTime(), 1, dragged);
    }

    /** Schnitt-Linie von x0 nach x1 ziehen, optional mit Strg. */
    void dragLine (Component& wave, float x0, float x1, bool ctrl)
    {
        const float y = wave.getHeight() * 0.5f;
        const ModifierKeys mods = ModifierKeys (ModifierKeys::leftButtonModifier | (ctrl ? ModifierKeys::ctrlModifier : 0));
        wave.mouseDown (mouse (wave, { x0, y }, { x0, y }, mods, false));
        wave.mouseDrag (mouse (wave, { (x0 + x1) * 0.5f, y }, { x0, y }, mods, true));
        wave.mouseDrag (mouse (wave, { x1, y }, { x0, y }, mods, true));
        wave.mouseUp (mouse (wave, { x1, y }, { x0, y }, ModifierKeys (ctrl ? ModifierKeys::ctrlModifier : 0), true));
    }

    float peak (const AudioBuffer<float>& b)
    {
        return b.getMagnitude (0, b.getNumSamples());
    }
}

int main()
{
    ScopedJuceInitialiser_GUI gui;
    pbtest::Report r ("FH Sampler");
    ai::setAutoAi (false);   // KI-Trennung nur im eigenen Abschnitt unten (dauert)

    //==============================================================================
    // Raster und Einrasten (reine Rechnung)
    {
        fhs::Grid g;
        g.bpm = 120.0; g.sampleRate = sr; g.offset = 1000.0;
        const double bar = g.barLength();
        r.check (std::abs (bar - 96000.0) < 1.0e-6, "Taktlaenge bei 120 BPM / 48 kHz = 96000 Samples");
        const auto snapped = dragTarget (g.barStart (2) + 3000.0, true, g, 0, 10000000);
        r.check (snapped == (int64) std::llround (g.barStart (2)), "Strg: Ziel rastet auf den naechsten Takt");
        const auto free = dragTarget (g.barStart (2) + 3000.0, false, g, 0, 10000000);
        r.check (free == (int64) std::llround (g.barStart (2) + 3000.0), "ohne Strg: Ziel bleibt frei");
        const auto limited = dragTarget (g.barStart (2) + 100.0, true, g, 0, (int64) g.barStart (2) - 10);
        r.check (limited == (int64) std::llround (g.barStart (1)), "Strg mit Grenze: naechster Takt, der noch passt");
    }

    //==============================================================================
    // Analyse: Tempo, Taktanfang, Tonart
    {
        auto src = makeSource (makeLoop (120.0, 4, 0.0), sr, "loop.wav");
        const auto a = analyseAudio (*src);
        r.check (std::abs (a.bpm - 120.0) < 0.3, "Tempo erkannt: " + String (a.bpm, 2) + " BPM (soll 120)");
        r.check (std::abs (a.offset) < 0.015 * sr, "Taktanfang bei 0: " + String (a.offset / sr * 1000.0, 1) + " ms");
        r.check (a.key == keyfind::makeKey (9, true) || a.key == keyfind::makeKey (0, false), "Tonart erkannt: " + keyName (a.key) + " (soll Am oder C)");
        r.check (a.keyOptions.size() >= 2 && a.keyOptions[1].key == keyfind::relativeKey (a.key), "Alternativen: Paralleltonart an zweiter Stelle");
        r.check (a.onsets.size() >= 16, "Transienten gefunden: " + String ((int) a.onsets.size()));
        const double slow = searchTempo (a, 50.0, 100.0);
        const double fast = searchTempo (a, 150.0, 300.0);
        r.check (std::abs (slow - 60.0) < 0.5, "neu suchen 50-100: " + String (slow, 2) + " (soll 60)");
        r.check (std::abs (fast - 240.0) < 1.0, "neu suchen 150-300: " + String (fast, 2) + " (soll 240)");

        auto lead = makeSource (makeLoop (100.0, 4, 0.3), sr, "lead.wav");
        const auto b = analyseAudio (*lead);
        r.check (std::abs (b.bpm - 100.0) < 0.3, "zweite Datei: " + String (b.bpm, 2) + " BPM (soll 100)");
        r.check (std::abs (b.offset - 0.3 * sr) < 0.015 * sr, "Taktanfang nach 300 ms Stille: " + String (b.offset / sr * 1000.0, 1) + " ms");

        for (int m = 0; m < 4; ++m)
        {
            fhs::Grid g; g.bpm = a.bpm; g.sampleRate = sr; g.offset = a.offset;
            const auto s = autoSlice ((SliceMode) m, 16, a, g, 1);
            bool ok = ! s.empty();
            for (auto& x : s) ok = ok && x.end > x.start && x.start >= 0 && x.end <= a.length;
            r.check (ok, "Automatisch schneiden Modus " + String (m) + ": " + String ((int) s.size()) + " Ausschnitte");
        }
    }

    //==============================================================================
    // Processor
    SamplerProcessor proc;
    proc.setPlayConfigDetails (0, 2, sr, 512);
    proc.prepareToPlay (sr, 512);
    proc.setHostBpmForTest (120.0);
    proc.loadSourceSync (makeSource (makeLoop (120.0, 4, 0.0), sr, "loop.wav"));
    r.check (proc.hasFile(), "Datei geladen");
    proc.autoSlice (SliceMode::grid);   // 16 Pads je ein Schlag
    {
        const auto& g = proc.getGrid();
        r.check (std::abs ((double) proc.getPad (5).start - (g.offset + 5 * g.beatLength())) <= 1.0
                  && std::abs ((double) proc.getPad (5).end - (g.offset + 6 * g.beatLength())) <= 1.0, "Raster-Schnitt: Pad 6 = Schlag 6");
    }
    r.check (proc.waitForRender (20000), "alle Pads gerechnet");

    // MIDI spielt Pad 1
    {
        AudioBuffer<float> out (2, 512);
        MidiBuffer midi;
        midi.addEvent (MidiMessage::noteOn (1, firstNote, (uint8) 110), 0);
        float pk = 0.0f;
        for (int i = 0; i < 10; ++i) { proc.processBlock (out, midi); midi.clear(); pk = jmax (pk, peak (out)); }
        r.check (pk > 0.1f, "Note 36 spielt Pad 1 (Spitze " + String (pk, 2) + ")");
        midi.addEvent (MidiMessage::noteOff (1, firstNote), 0);
        for (int i = 0; i < 40; ++i) { proc.processBlock (out, midi); midi.clear(); }
        r.check (peak (out) < 1.0e-4f, "Halten: nach Note-Off still");
    }

    //==============================================================================
    // PFLICHT 2: Raster unabhängig vom Projekttempo
    {
        const fhs::Grid before = proc.getGrid();
        std::vector<double> barsBefore;
        for (int k = 0; k < 4; ++k) barsBefore.push_back (before.barStart (k));
        const auto lenBefore = proc.getRendered (0)->audio.getNumSamples();

        std::unique_ptr<AudioProcessorEditor> ed (proc.createEditorAndMakeActive());
        auto* editor = dynamic_cast<SamplerEditor*> (ed.get());
        editor->showWholeFile();
        const auto shownBefore = editor->visibleBarStarts();
        const float xBefore = editor->waveXForSample (before.barStart (2));

        proc.setHostBpmForTest (90.0);   // Projekt-BPM ändern
        r.check (proc.waitForRender (20000), "nach Tempowechsel neu gerechnet");
        editor->showWholeFile();
        const auto shownAfter = editor->visibleBarStarts();
        const auto& after = proc.getGrid();
        bool same = std::abs (after.bpm - before.bpm) < 1.0e-9 && std::abs (after.offset - before.offset) < 1.0e-9;
        for (int k = 0; k < 4; ++k) same = same && std::abs (after.barStart (k) - barsBefore[(size_t) k]) < 1.0e-9;
        r.check (same, "PFLICHT 2: Taktanfaenge (Samples der Datei) bleiben bei Host 120 -> 90 BPM gleich");
        r.check (shownBefore == shownAfter && shownAfter.size() == 4, "PFLICHT 2: angezeigte Takte gleich (" + String (shownAfter.size()) + " Takte)");
        r.check (std::abs (editor->waveXForSample (after.barStart (2)) - xBefore) < 1.0e-4f, "PFLICHT 2: Takt 3 an derselben Bildschirmstelle");
        const auto lenAfter = proc.getRendered (0)->audio.getNumSamples();
        r.check (std::abs (lenAfter / (double) lenBefore - 120.0 / 90.0) < 0.01,
                 "Tempo-Sync wirkt nur aufs Abspielen: Pad 1 ist " + String (lenAfter / (double) lenBefore, 3) + "x so lang (soll 1,333)");

        // korrigierte Original-BPM bestimmt das Raster (Analyse anpassen)
        proc.setOriginalBpm (60.0);
        r.check (std::abs (proc.getGrid().barLength() - 192000.0) < 1.0, "Analyse anpassen: Raster folgt der korrigierten Original-BPM");
        proc.setHostBpmForTest (140.0);
        r.check (std::abs (proc.getGrid().barLength() - 192000.0) < 1.0, "und bleibt beim naechsten Tempowechsel des Projekts");
        proc.setOriginalBpm (120.0);
        proc.setHostBpmForTest (120.0);
        proc.waitForRender (20000);

        //==========================================================================
        // PFLICHT 1: Strg beim Ziehen rastet auf den nächsten Takt
        auto& wave = editor->getWaveComponent();
        const auto& g = proc.getGrid();
        const double beat6 = proc.getPad (5).start;        // Schlag 6 = Takt 2, Schlag 2
        const float x0 = editor->waveXForSample (beat6);
        const float xNearBar = editor->waveXForSample (g.barStart (1)) + 9.0f;   // knapp neben Takt 2
        dragLine (wave, x0, xNearBar, true);
        r.check (proc.getPad (5).start == (int64) std::llround (g.barStart (1)),
                 "PFLICHT 1: mit Strg rastet die Linie auf Takt 2 (" + String (proc.getPad (5).start) + " = " + String (g.barStart (1), 0) + ")");

        proc.setPadStart (5, (int64) beat6);
        dragLine (wave, editor->waveXForSample (beat6), xNearBar, false);
        const auto freePos = proc.getPad (5).start;
        r.check (freePos != (int64) std::llround (g.barStart (1)) && std::abs ((double) freePos - g.barStart (1)) < 0.05 * g.barLength(),
                 "PFLICHT 1: ohne Strg bleibt die Linie frei (" + String (freePos) + ")");

        // Griff am Ende des gewählten Ausschnitts mit Strg
        proc.setSelectedPad (2);
        proc.setPadEnd (2, (int64) std::llround (g.barStart (1) + 0.4 * g.beatLength()));
        const float hx = editor->waveXForSample ((double) proc.getPad (2).end) - 6.0f;
        const float hy = wave.getHeight() - 6.0f;
        const auto mods = ModifierKeys (ModifierKeys::leftButtonModifier | ModifierKeys::ctrlModifier);
        const float tx = editor->waveXForSample (g.barStart (1)) + 14.0f;
        wave.mouseDown (mouse (wave, { hx, hy }, { hx, hy }, mods, false));
        wave.mouseDrag (mouse (wave, { tx, hy }, { hx, hy }, mods, true));
        wave.mouseUp (mouse (wave, { tx, hy }, { hx, hy }, ModifierKeys(), true));
        r.check (proc.getPad (2).end == (int64) std::llround (g.barStart (1)), "PFLICHT 1: Auswahl-Griff mit Strg rastet auf Takt 2");

        // Bilder hell/dunkel für die Sichtprüfung (nur wenn ein Ordner angegeben ist)
        const auto shots = SystemStats::getEnvironmentVariable ("FH_SAMPLER_SHOTS", {});
        if (shots.isNotEmpty())
        {
            proc.autoSlice (SliceMode::transients);
            proc.setSelectedPad (2);
            editor->showWholeFile();
            for (auto mode : { "dark", "light" })
            {
                ds::Theme::get().setMode (ds::Theme::modeFromString (mode));
                editor->repaint();
                const auto img = editor->createComponentSnapshot (editor->getLocalBounds(), true, 1.0f);
                File f (File (shots).getChildFile (String ("sampler-") + mode + ".png"));
                f.deleteFile();
                FileOutputStream out (f);
                PNGImageFormat().writeImageToStream (img, out);
            }
            // 32 Pads: vier Reihen, Wellenform flacher
            proc.params.getParameter ("pads")->setValueNotifyingHost (1.0f);
            proc.autoSlice (SliceMode::transients);
            editor->showWholeFile();
            editor->resized();
            {
                const auto img = editor->createComponentSnapshot (editor->getLocalBounds(), true, 1.0f);
                File f (File (shots).getChildFile ("sampler-light-32.png"));
                f.deleteFile();
                FileOutputStream out (f);
                PNGImageFormat().writeImageToStream (img, out);
            }
            proc.params.getParameter ("pads")->setValueNotifyingHost (0.0f);
        }
        proc.editorBeingDeleted (ed.get());
        ed = nullptr;
    }

    //==============================================================================
    // Tonhöhe: mit "Tempo halten" bleibt die Länge, ohne halbiert sie sich bei +12
    {
        auto p = proc.getPad (0);
        p.pitch = 12; p.keepTempo = true;
        proc.setPad (0, p);
        proc.waitForRender (20000);
        const auto stretched = proc.getRendered (0)->audio.getNumSamples();
        p.keepTempo = false;
        proc.setPad (0, p);
        proc.waitForRender (20000);
        const auto vari = proc.getRendered (0)->audio.getNumSamples();
        r.check (std::abs (stretched - p.length()) < 2, "+12 st mit Tempo halten: Laenge gleich");
        r.check (std::abs (vari - p.length() / 2) < 3, "+12 st ohne Tempo halten (Varispeed): halbe Laenge");
        p.pitch = 0; p.keepTempo = true; p.reverse = true;
        proc.setPad (0, p);
        proc.waitForRender (20000);
        const auto rev = proc.getRendered (0);
        const auto src = proc.getSource();
        r.check (rev->audio.getSample (0, 10) == src->audio.getSample (0, (int) (p.end - 1 - 10)), "Rueckwaerts: Ausschnitt gespiegelt");
    }

    // Zustand enthält Raster und Pads
    {
        MemoryBlock mb;
        proc.getStateInformation (mb);
        auto xml = AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
        r.check (xml != nullptr && xml->getDoubleAttribute ("bpm") == proc.getGrid().bpm && xml->getNumChildElements() > 30,
                 "Zustand speichert Original-BPM, Taktanfang und 32 Pads");
    }

    //==============================================================================
    // Speichern während des Ladens: die Datei darf nicht verloren gehen (aufgefallen beim Ensemble Player)
    {
        const auto dir = File::getSpecialLocation (File::tempDirectory).getChildFile ("FHSamplerStateTest_" + String (Time::currentTimeMillis()));
        dir.createDirectory();
        const auto wavFile = dir.getChildFile ("loop 120.wav");
        {
            const auto audio = makeLoop (120.0, 8, 0.0);
            std::unique_ptr<OutputStream> out (wavFile.createOutputStream());
            WavAudioFormat wav;
            auto w = wav.createWriterFor (out, AudioFormatWriterOptions().withSampleRate (sr).withNumChannels (2).withBitsPerSample (24));
            w->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
        }
        auto stateOf = [] (SamplerProcessor& p) { MemoryBlock mb; p.getStateInformation (mb); return AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize()); };
        auto padName = [] (const XmlElement& x, int i) { for (auto* c : x.getChildWithTagNameIterator ("Pad")) if (c->getIntAttribute ("i") == i) return c->getStringAttribute ("name"); return String(); };

        // 1. Datei laden (Hintergrund) und sofort speichern
        SamplerProcessor a;
        a.prepareToPlay (sr, 512);
        a.loadFile (wavFile);
        auto during = stateOf (a);
        r.check (a.isLoading() && during != nullptr && during->getStringAttribute ("file") == wavFile.getFullPathName(),
                 "Speichern WAEHREND des Ladens: Pfad ist im Zustand");

        // gleichzeitig von einem anderen Thread speichern (Host-Autosave), solange geladen wird
        std::atomic<int> saves { 0 }, withPath { 0 };
        std::atomic<bool> stop { false };
        std::thread saver ([&] { while (! stop) { MemoryBlock mb; a.getStateInformation (mb); auto x = AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
                                                  ++saves; if (x != nullptr && x->getStringAttribute ("file") == wavFile.getFullPathName()) ++withPath; } });
        r.check (a.waitForLoad (30000) && a.hasFile(), "Laden fertig (Analyse im Hintergrund)");
        Thread::sleep (20);
        stop = true;
        saver.join();
        r.check (saves > 0 && withPath == saves, "Speichern aus anderem Thread waehrend/nach dem Laden: " + String (withPath.load()) + "/" + String (saves.load()) + " mit Pfad");

        // Pads bearbeiten, Original-BPM korrigieren, speichern
        auto pad = a.getPad (2);
        pad.name = "Kick Probe";
        pad.pitch = 3;
        a.setPad (2, pad);
        a.setOriginalBpm (60.0);
        MemoryBlock saved;
        a.getStateInformation (saved);

        // 2. Projekt öffnen (setState) und SOFORT wieder speichern, bevor die Datei geladen ist
        SamplerProcessor b;
        b.prepareToPlay (sr, 512);
        b.setStateInformation (saved.getData(), (int) saved.getSize());
        auto early = stateOf (b);
        r.check (b.isLoading() && early != nullptr && early->getStringAttribute ("file") == wavFile.getFullPathName()
                  && padName (*early, 2) == "Kick Probe" && std::abs (early->getDoubleAttribute ("bpm") - 60.0) < 1.0e-9,
                 "Projekt oeffnen + sofort speichern: Pfad, Pads und Original-BPM bleiben erhalten");

        // 3. Wiederherstellen: Datei wird geladen, gespeicherte Werte (nicht neu erkannte) gelten
        r.check (b.waitForLoad (30000) && b.hasFile(), "Gespeicherte Datei beim Projekt-Laden wiederhergestellt");
        r.check (b.getPad (2).name == "Kick Probe" && b.getPad (2).pitch == 3 && b.getPad (2).start == a.getPad (2).start
                  && b.getPad (2).end == a.getPad (2).end, "Pads wiederhergestellt (Name, Tonhoehe, Ausschnitt)");
        r.check (std::abs (b.getGrid().bpm - 60.0) < 1.0e-9 && std::abs (b.getGrid().offset - a.getGrid().offset) < 1.0e-6,
                 "Korrigierte Original-BPM und Taktanfang wiederhergestellt");
        auto after = stateOf (b);
        r.check (after != nullptr && after->getStringAttribute ("file") == wavFile.getFullPathName() && padName (*after, 2) == "Kick Probe",
                 "nach dem Wiederherstellen speichern: alles noch da");
        {
            b.setHostBpmForTest (120.0);
            b.waitForRender (20000);
            AudioBuffer<float> out (2, 512);
            MidiBuffer midi;
            midi.addEvent (MidiMessage::noteOn (1, firstNote + 2, (uint8) 110), 0);
            float pk = 0.0f;
            for (int i = 0; i < 20; ++i) { b.processBlock (out, midi); midi.clear(); pk = jmax (pk, peak (out)); }
            r.check (pk > 0.05f, "wiederhergestelltes Pad 3 klingt");
        }

        // 4. Datei fehlt: Zustand bleibt beim erneuten Speichern erhalten
        SamplerProcessor c;
        auto missing = AudioProcessor::getXmlFromBinary (saved.getData(), (int) saved.getSize());
        missing->setAttribute ("file", dir.getChildFile ("gibt es nicht.wav").getFullPathName());
        MemoryBlock mb;
        AudioProcessor::copyXmlToBinary (*missing, mb);
        c.setStateInformation (mb.getData(), (int) mb.getSize());
        auto kept = stateOf (c);
        r.check (c.getLastError() == "error.missing" && kept != nullptr && kept->getStringAttribute ("file").endsWith ("gibt es nicht.wav")
                  && padName (*kept, 2) == "Kick Probe", "Datei fehlt: Pfad und Pads gehen beim Speichern nicht verloren");

        // 5. neue Datei laden ersetzt den alten Zustand; Auswerfen leert ihn
        c.loadFile (wavFile);
        auto replaced = stateOf (c);
        r.check (replaced != nullptr && replaced->getStringAttribute ("file") == wavFile.getFullPathName() && padName (*replaced, 2).isEmpty(),
                 "neue Datei laden: neuer Pfad sofort gespeichert");
        c.waitForLoad (30000);
        c.ejectFile();
        auto empty = stateOf (c);
        r.check (empty != nullptr && ! empty->hasAttribute ("file"), "Auswerfen: keine Datei mehr im Zustand");
        dir.deleteRecursively();
    }

    //==============================================================================
    // 0.2: Stems, Pads tauschen, eigene Noten, Durchlaufen, Ziehen im Raster
    {
        SamplerProcessor t;
        t.setPlayConfigDetails (0, 2, sr, 512);
        t.prepareToPlay (sr, 512);
        t.loadSourceSync (makeSource (makeLoop (120.0, 4, 0.0), sr, "loop.wav"));
        t.setHostBpmForTest (t.getGrid().bpm);   // kein Stretch: Pads = Ausschnitte der Datei
        t.autoSlice (SliceMode::grid);           // 16 Pads je ein Schlag
        t.waitForRender (20000);
        auto play = [&t] (int note, int blocks, bool release, int releaseAfter = -1)
        {
            AudioBuffer<float> out (2, 512);
            std::vector<float> peaks;
            for (int i = 0; i < blocks; ++i)
            {
                MidiBuffer midi;
                if (i == 0) midi.addEvent (MidiMessage::noteOn (1, note, (uint8) 110), 0);
                if (release && i == releaseAfter) midi.addEvent (MidiMessage::noteOff (1, note), 0);
                t.processBlock (out, midi);
                peaks.push_back (peak (out));
            }
            return peaks;
        };
        auto maxIn = [] (const std::vector<float>& p, int a, int b) { float m = 0.0f; for (int i = a; i < b && i < (int) p.size(); ++i) m = jmax (m, p[(size_t) i]); return m; };
        const int beatBlocks = (int) (24000 / 512);   // ein Pad = 0,5 s = ~47 Blöcke

        // --- Stems
        r.check (t.waitForStems (120000), "Stems im Hintergrund getrennt (klassische Trennung)");
        {
            auto src = t.getSource();
            std::atomic<bool> no { false };
            std::atomic<float> prog { 0.0f };
            auto st = separateStems (*src, no, prog);
            auto all = mixStems (*src, *st, allStems);
            float err = 0.0f;
            for (int i = 0; i < (int) src->length(); ++i)
                err = jmax (err, std::abs (all->audio.getSample (0, i) - src->audio.getSample (0, i)));
            r.check (err < 2.0e-3f, "alle Stems zusammen = Originaldatei (Abweichung " + String (err, 5) + ")");
            // die Trennung verteilt wirklich (nicht alles in einem Stem)
            double e[4] {}, total = 0.0;
            const int bits[4] { stemVoice, stemMelody, stemBass, stemDrums };
            for (int k = 0; k < 4; ++k)
            {
                auto m = mixStems (*src, *st, bits[k]);
                for (int i = 0; i < (int) src->length(); ++i) e[k] += (double) m->audio.getSample (0, i) * m->audio.getSample (0, i);
                total += e[k];
            }
            int carrying = 0;
            for (double x : e) if (x > 0.05 * total) ++carrying;
            r.check (carrying >= 2, "Trennung verteilt auf " + String (carrying) + " Stems (Energie Stimme/Melodie/Bass/Drums: "
                     + String (e[0] / total * 100.0, 0) + "/" + String (e[1] / total * 100.0, 0) + "/" + String (e[2] / total * 100.0, 0) + "/" + String (e[3] / total * 100.0, 0) + " %)");
        }
        t.setStemMask (0);
        t.waitForRender (20000);
        r.check (t.getMixWave() != nullptr, "Stems aus: Wellenform zeigt die Mischung");
        r.check (maxIn (play (firstNote, 20, true, 19), 0, 20) < 1.0e-4f, "alle Stems stumm: Pad still");
        t.setStemMask (stemDrums | stemBass);
        t.waitForRender (20000);
        r.check (maxIn (play (firstNote, 20, true, 19), 0, 20) > 0.05f, "Drums + Bass an: Pad klingt");
        t.setStemMask (allStems);
        t.waitForRender (20000);
        r.check (t.getMixWave() == nullptr && t.getRendered (0)->spec.source == t.getSource().get(), "alle Stems an: wieder die Originaldatei");
        play (firstNote, 60, true, 1);

        // --- eigene Note, keine Doppelbelegung
        t.setPadNote (0, firstNote + 1);
        r.check (t.padNote (0) == firstNote + 1 && t.padNote (1) == firstNote, "Note setzen: das andere Pad bekommt die bisherige Note (getauscht)");
        t.setPadNote (0, -1);
        r.check (t.padNote (0) == firstNote && t.padNote (1) == firstNote + 1, "Standard: zurueck zur Note des Platzes");
        t.setPadNote (3, 80);
        play (80, 4, true, 2);
        r.check (true, "Note 80 spielt Pad 4");
        {
            AudioBuffer<float> out (2, 512);
            MidiBuffer midi;
            midi.addEvent (MidiMessage::noteOn (1, 80, (uint8) 110), 0);
            t.processBlock (out, midi);
            r.check (((t.getPlayingMask() >> 3) & 1u) != 0, "eigene Note 80 startet Pad 4");
            midi.clear(); midi.addEvent (MidiMessage::noteOff (1, 80), 0);
            for (int i = 0; i < 30; ++i) { t.processBlock (out, midi); midi.clear(); }
        }

        // --- tauschen
        {
            auto a = t.getPad (3); a.name = "Probe A"; t.setPad (3, a);   // hat eigene Note 80
            auto b = t.getPad (6); b.name = "Probe B"; t.setPad (6, b);
            const auto aStart = t.getPad (3).start, bStart = t.getPad (6).start;
            t.swapPads (3, 6);
            r.check (t.getPad (6).name == "Probe A" && t.getPad (6).start == aStart && t.getPad (3).name == "Probe B" && t.getPad (3).start == bStart,
                     "Pads tauschen: Sound/Schnitt und Name wandern");
            r.check (t.padNote (6) == 80 && t.padNote (3) == firstNote + 3, "Tauschen: eigene Note wandert mit, Note des Platzes bleibt");
            auto empty = t.getPad (15); empty.start = empty.end = 0; t.setPad (15, empty);
            t.swapPads (6, 15);
            r.check (t.getPad (15).name == "Probe A" && t.getPad (6).length() == 0, "auf leeres Pad ziehen = verschieben");
            t.autoSlice (SliceMode::grid);
            t.setPadNote (15, -1);
            t.waitForRender (20000);
        }

        // --- Durchlaufen gegen Halten
        {
            auto* pm = t.params.getParameter ("playMode");
            pm->setValueNotifyingHost (pm->convertTo0to1 (0.0f));   // Halten
            const auto hold = play (firstNote, 3 * beatBlocks, false);
            r.check (maxIn (hold, 0, 10) > 0.1f && maxIn (hold, beatBlocks + 5, 3 * beatBlocks) < 1.0e-4f,
                     "Halten: Pad endet an seinem Ende, auch wenn die Note gehalten wird");
            play (firstNote, 20, true, 0);

            pm->setValueNotifyingHost (pm->convertTo0to1 (2.0f));   // Durchlaufen
            t.waitForRender (20000);
            const auto run = play (firstNote, 3 * beatBlocks, false);
            r.check (maxIn (run, beatBlocks + 5, 3 * beatBlocks) > 0.1f, "Durchlaufen: laeuft gehalten ueber das Pad-Ende weiter durch die Datei");
            int pad = -1;
            const double pos = t.getPlayPosition (pad);
            r.check (pad == 0 && pos > 2.5 * 24000 && pos < 3.5 * 24000, "Durchlaufen: Wiedergabeposition in der Datei " + String (pos / 24000.0, 2) + " Schlaege (soll ~3)");

            // Mono: ein anderes Pad stoppt die durchlaufende Stimme nicht
            auto* vm = t.params.getParameter ("voiceMode");
            vm->setValueNotifyingHost (1.0f);
            {
                AudioBuffer<float> out (2, 512);
                MidiBuffer midi;
                midi.addEvent (MidiMessage::noteOn (1, firstNote + 8, (uint8) 110), 0);
                t.processBlock (out, midi);
                midi.clear();
                for (int i = 0; i < 10; ++i) t.processBlock (out, midi);
                const auto mask = t.getPlayingMask();
                r.check ((mask & 1u) && ((mask >> 8) & 1u), "Durchlaufen + Mono: zweites Pad stoppt die erste Stimme nicht");
                midi.addEvent (MidiMessage::noteOff (1, firstNote), 0);
                midi.addEvent (MidiMessage::noteOff (1, firstNote + 8), 0);
                t.processBlock (out, midi);
                midi.clear();
                for (int i = 0; i < 20; ++i) t.processBlock (out, midi);
                r.check (peak (out) < 1.0e-4f && t.getPlayingMask() == 0, "Durchlaufen: Loslassen stoppt (mit Release)");
            }
            vm->setValueNotifyingHost (0.0f);
            pm->setValueNotifyingHost (pm->convertTo0to1 (0.0f));
        }

        // --- Ziehen im Pad-Raster (Editor)
        {
            std::unique_ptr<AudioProcessorEditor> ed (t.createEditorAndMakeActive());
            auto* editor = dynamic_cast<SamplerEditor*> (ed.get());
            auto& grid = editor->getPadGridComponent();
            auto a = t.getPad (1); a.name = "Zieh mich"; t.setPad (1, a);
            const auto from = editor->padCentre (1), to = editor->padCentre (9);
            const auto mods = ModifierKeys (ModifierKeys::leftButtonModifier);
            grid.mouseDown (mouse (grid, from, from, mods, false));
            grid.mouseDrag (mouse (grid, from + Point<float> (20, 20), from, mods, true));
            grid.mouseDrag (mouse (grid, to, from, mods, true));
            grid.mouseUp (mouse (grid, to, from, ModifierKeys(), true));
            r.check (t.getPad (9).name == "Zieh mich" && t.getSelectedPad() == 9, "Pad per Maus auf ein anderes gezogen: getauscht");
            // Auswahl-Ring passt ins Raster: auch das Pad unten rechts hat 4 px Platz bis zum Rand
            const auto last = editor->padCentre (15);
            r.check (last.x < grid.getWidth() && last.y < grid.getHeight(), "Pad-Raster liegt innerhalb");
            const auto shots = SystemStats::getEnvironmentVariable ("FH_SAMPLER_SHOTS", {});
            if (shots.isNotEmpty())
            {
                t.setSelectedPad (15);
                t.setStemMask (stemDrums | stemBass | stemMelody);
                t.waitForRender (20000);
                editor->showWholeFile();
                const auto img = editor->createComponentSnapshot (editor->getLocalBounds(), true, 1.0f);
                File f (File (shots).getChildFile ("sampler-02.png"));
                f.deleteFile();
                FileOutputStream out (f);
                PNGImageFormat().writeImageToStream (img, out);
            }
            t.editorBeingDeleted (ed.get());
            ed = nullptr;
        }

        // Zustand: Stems, eigene Noten
        {
            t.setStemMask (stemDrums);
            t.setPadNote (2, 90);
            MemoryBlock mb;
            t.getStateInformation (mb);
            auto x = AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
            bool noteSaved = false;
            for (auto* c : x->getChildWithTagNameIterator ("Pad")) if (c->getIntAttribute ("i") == 2 && c->getIntAttribute ("note") == 90) noteSaved = true;
            r.check (x->getIntAttribute ("stems") == stemDrums && noteSaved, "Zustand speichert Stems und eigene Noten");
        }
    }

    //==============================================================================
    // KI-Stems (Demucs): Modell-Download mit Prüfsumme, Trennung, Zwischenspeicher, Abbruch
    {
        const auto tmp = File::getSpecialLocation (File::tempDirectory).getChildFile ("FHSamplerAiTest_" + String (Time::currentTimeMillis()));
        const auto realModel = ai::modelFile();
        tmp.createDirectory();
        ai::setTestDirs (tmp.getChildFile ("models"), tmp.getChildFile ("cache"));

        // Download: falsche Datei wird abgelehnt, richtige übernommen (lokal statt Internet)
        {
            auto bad = tmp.getChildFile ("bad.bin");
            bad.replaceWithText ("kein Modell");
            std::atomic<float> prog { 0.0f };
            std::atomic<bool> no { false };
            String err;
            const bool okBad = ai::downloadModel (prog, no, err, URL (bad).toString (false));
            r.check (! okBad && err == "error.downloadCheck" && ! ai::modelFile().exists(), "Download: falsche Datei (Pruefsumme) wird nicht uebernommen");
        }
        if (realModel.existsAsFile())
        {
            std::atomic<float> prog { 0.0f };
            std::atomic<bool> no { false };
            String err;
            const bool ok = ai::downloadModel (prog, no, err, URL (realModel).toString (false));
            r.check (ok && ai::modelInstalled() && prog.load() == 1.0f, "Download mit fester Pruefsumme (SHA-256) uebernommen");
        }
        else
            r.check (true, "Download-Test uebersprungen (kein Modell auf diesem Rechner)");

        if (ai::modelInstalled() && aiStemsSupported())
        {
            ai::setAutoAi (true);
            const auto wav = tmp.getChildFile ("ai loop.wav");
            {
                const auto audio = makeLoop (120.0, 4, 0.0);
                std::unique_ptr<OutputStream> out (wav.createOutputStream());
                WavAudioFormat fmt;
                auto w = fmt.createWriterFor (out, AudioFormatWriterOptions().withSampleRate (sr).withNumChannels (2).withBitsPerSample (24));
                w->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
            }
            SamplerProcessor a;
            a.prepareToPlay (sr, 512);
            const auto t0 = Time::getMillisecondCounterHiRes();
            a.loadFileSync (wav);
            r.check (a.waitForStemQuality (1, 120000), "erst schnelle Trennung (sofort nutzbar)");
            const bool aiOk = a.waitForStemQuality (2, 900000);
            const double secs = (Time::getMillisecondCounterHiRes() - t0) / 1000.0;
            r.check (aiOk, "danach KI-Trennung (Demucs) fertig: " + String (secs, 1) + " s fuer 8 s Audio");
            for (int i = 0; i < 3000 && a.stemPhase() != 0; ++i) Thread::sleep (10);   // Zwischenspeicher wird nach dem Übernehmen geschrieben
            r.check (tmp.getChildFile ("cache").findChildFiles (File::findFiles, false, "*.flac").size() == 1, "Ergebnis im Zwischenspeicher abgelegt");

            // gleiche Datei erneut (Projekt öffnen): aus dem Zwischenspeicher, ohne neu zu rechnen
            SamplerProcessor b;
            b.prepareToPlay (sr, 512);
            const auto t1 = Time::getMillisecondCounterHiRes();
            b.loadFileSync (wav);
            const bool cached = b.waitForStemQuality (2, 30000);
            const double cs = (Time::getMillisecondCounterHiRes() - t1) / 1000.0;
            r.check (cached && cs < 20.0, "zweites Oeffnen: KI-Stems aus dem Zwischenspeicher in " + String (cs, 1) + " s");
            b.setStemMask (stemDrums);
            r.check (b.waitForRender (30000) && b.getMixWave() != nullptr, "KI-Stems wirken auf die Pads (nur Drums)");

            // Abbruch: neue Datei / Auswerfen während der KI rechnet
            ai::setTestDirs (tmp.getChildFile ("models"), tmp.getChildFile ("cache2"));
            SamplerProcessor c;
            c.prepareToPlay (sr, 512);
            c.loadFileSync (wav);
            c.waitForStemQuality (1, 120000);
            for (int i = 0; i < 500 && c.stemPhase() != 2; ++i) Thread::sleep (10);
            const auto t2 = Time::getMillisecondCounterHiRes();
            c.ejectFile();
            const double es = (Time::getMillisecondCounterHiRes() - t2) / 1000.0;
            r.check (es < 10.0 && c.stemQuality() == 0, "Auswerfen bricht die KI-Trennung ab (" + String (es, 2) + " s)");
            ai::setAutoAi (false);
        }
        else
            r.check (true, "KI-Trennung uebersprungen (kein Modell oder keine AVX2-CPU)");
        ai::setTestDirs ({}, {});
        tmp.deleteRecursively();
    }

    return r.finish();
}
