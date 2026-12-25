// FH Sampler - Host-Prüfung (wie pluginval, aber ohne Download): lädt die gebaute .vst3 über JUCEs VST3-Host,
// prüft Busse/MIDI, spielt Noten in mehreren Block-Größen und Raten, Zustand speichern/laden, Editor öffnen/schließen.
//   PbSamplerHostCheck.exe "<Pfad>\FH Sampler.vst3" [Audiodatei]
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "PbTest.h"

using namespace juce;

int main (int argc, char** argv)
{
    ScopedJuceInitialiser_GUI gui;
    pbtest::Report r ("FH Sampler - Host-Pruefung (VST3)");
    if (argc < 2) { std::printf ("Aufruf: PbSamplerHostCheck <FH Sampler.vst3> [audio]\n"); return 2; }

    AudioPluginFormatManager fm;
    fm.addFormat (std::make_unique<VST3PluginFormat>());
    OwnedArray<PluginDescription> found;
    VST3PluginFormat vst3;
    vst3.findAllTypesForFile (found, String::fromUTF8 (argv[1]));
    if (! r.check (found.size() == 1, "VST3 gefunden: " + String (found.size()) + " Plugin(s)")) return r.finish();
    const auto& d = *found[0];
    r.check (d.name == "FH Sampler" && d.manufacturerName == "Faderhaus", "Name/Hersteller: " + d.name + " / " + d.manufacturerName);
    r.check (d.isInstrument, "als Instrument gemeldet (" + d.category + ")");

    for (double rate : { 44100.0, 48000.0, 96000.0 })
        for (int bs : { 32, 512, 2048 })
        {
            String err;
            auto p = fm.createPluginInstance (d, rate, bs, err);
            if (! r.check (p != nullptr, "Instanz " + String (rate) + " Hz / " + String (bs) + ": " + err)) continue;
            r.check (p->acceptsMidi() && p->getTotalNumOutputChannels() == 2 && p->getTotalNumInputChannels() == 0, "MIDI rein, Stereo raus");
            p->prepareToPlay (rate, bs);
            AudioBuffer<float> buf (2, bs);
            MidiBuffer midi;
            bool finite = true;
            Random rnd (3);
            for (int i = 0; i < 200; ++i)
            {
                midi.clear();
                if (i % 7 == 0) midi.addEvent (MidiMessage::noteOn (1, 36 + rnd.nextInt (32), (uint8) 100), rnd.nextInt (bs));
                if (i % 11 == 0) midi.addEvent (MidiMessage::noteOff (1, 36 + rnd.nextInt (32)), rnd.nextInt (bs));
                p->processBlock (buf, midi);
                for (int c = 0; c < 2; ++c)
                    for (int k = 0; k < bs; ++k)
                        finite = finite && std::isfinite (buf.getSample (c, k));
            }
            r.check (finite, "200 Bloecke mit Noten ohne Datei: keine NaN");
            p->releaseResources();
        }

    String err;
    auto p = fm.createPluginInstance (d, 48000.0, 512, err);
    p->prepareToPlay (48000.0, 512);
    // Parameter ansprechen
    int params = 0;
    for (auto* prm : p->getParameters()) { prm->setValueNotifyingHost (prm->getDefaultValue()); ++params; }
    r.check (params >= 6, "Parameter: " + String (params));
    MemoryBlock state;
    p->getStateInformation (state);
    p->setStateInformation (state.getData(), (int) state.getSize());
    r.check (state.getSize() > 0, "Zustand speichern/laden (" + String ((int) state.getSize()) + " Bytes)");
    for (int i = 0; i < 3; ++i)
    {
        std::unique_ptr<AudioProcessorEditor> ed (p->createEditorIfNeeded());
        r.check (ed != nullptr && ed->getWidth() > 600, "Editor oeffnen/schliessen #" + String (i + 1));
        if (ed != nullptr) { ed->setSize (900, 585); p->editorBeingDeleted (ed.get()); }
    }
    p->releaseResources();
    p = nullptr;

    //==========================================================================
    // Projekt mit Datei: Zustand setzen, SOFORT speichern (Datei lädt noch), dann laden lassen und spielen
    {
        const auto dir = File::getSpecialLocation (File::tempDirectory).getChildFile ("FHSamplerHostCheck_" + String (Time::currentTimeMillis()));
        dir.createDirectory();
        const auto wavFile = dir.getChildFile ("host loop.wav");
        {
            AudioBuffer<float> audio (2, 48000 * 4);
            for (int i = 0; i < audio.getNumSamples(); ++i)
            {
                const double t = std::fmod (i / 48000.0, 0.5);
                const float v = 0.8f * (float) (std::exp (-t * 18.0) * std::sin (MathConstants<double>::twoPi * 60.0 * t));
                audio.setSample (0, i, v); audio.setSample (1, i, v);
            }
            std::unique_ptr<OutputStream> out (wavFile.createOutputStream());
            WavAudioFormat wav;
            auto w = wav.createWriterFor (out, AudioFormatWriterOptions().withSampleRate (48000.0).withNumChannels (2).withBitsPerSample (24));
            w->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
        }
        XmlElement root ("FHSampler");
        root.setAttribute ("version", 1);
        root.setAttribute ("file", wavFile.getFullPathName());
        root.setAttribute ("bpm", 120.0);
        root.setAttribute ("offset", 0.0);
        root.setAttribute ("key", -1);
        root.setAttribute ("stems", 12);   // Bass + Drums

        for (int i = 0; i < 32; ++i)
        {
            auto* pad = root.createNewChildElement ("Pad");
            pad->setAttribute ("i", i);
            pad->setAttribute ("start", i * 24000);
            pad->setAttribute ("end", (i + 1) * 24000);
            pad->setAttribute ("name", i == 0 ? "Host Kick" : "");
            pad->setAttribute ("colour", i % 8);
            pad->setAttribute ("note", i == 0 ? 70 : -1);   // eigene Note für Pad 1
        }
        // Der JUCE-VST3-Host verpackt den Zustand des Plugins (IComponent) Base64-kodiert in <VST3PluginState>
        MemoryBlock inner, in;
        AudioProcessor::copyXmlToBinary (root, inner);
        {
            XmlElement wrap ("VST3PluginState");
            wrap.createNewChildElement ("IComponent")->addTextElement (inner.toBase64Encoding());
            AudioProcessor::copyXmlToBinary (wrap, in);
        }

        auto q = fm.createPluginInstance (d, 48000.0, 512, err);
        q->prepareToPlay (48000.0, 512);
        q->setStateInformation (in.getData(), (int) in.getSize());
        auto readState = [&q]
        {
            MemoryBlock mb;
            q->getStateInformation (mb);
            auto wrap = AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
            MemoryBlock comp;
            if (wrap == nullptr || wrap->getChildByName ("IComponent") == nullptr
                || ! comp.fromBase64Encoding (wrap->getChildByName ("IComponent")->getAllSubText()))
                return std::unique_ptr<XmlElement>();
            return AudioProcessor::getXmlFromBinary (comp.getData(), (int) comp.getSize());
        };
        auto early = readState();
        r.check (early != nullptr && early->getStringAttribute ("file") == wavFile.getFullPathName()
                  && early->getChildByAttribute ("i", "0") != nullptr && early->getChildByAttribute ("i", "0")->getStringAttribute ("name") == "Host Kick",
                 "VST3: sofort nach dem Projekt-Laden speichern -> Datei und Pads im Zustand");

        // Nachrichten abarbeiten, bis das Plugin die Datei übernommen hat, dabei Pad 1 anspielen
        float pk = 0.0f;
        const auto until = Time::getMillisecondCounter() + 20000;
        AudioBuffer<float> buf (2, 512);
        MidiBuffer midi;
        int block = 0;
        while (Time::getMillisecondCounter() < until && pk < 0.05f)
        {
            MessageManager::getInstance()->runDispatchLoopUntil (20);
            midi.clear();
            if (block++ % 40 == 0) midi.addEvent (MidiMessage::noteOn (1, 70, (uint8) 110), 0);
            q->processBlock (buf, midi);
            pk = jmax (pk, buf.getMagnitude (0, 512));
        }
        r.check (pk > 0.05f, "VST3: gespeicherte Datei wiederhergestellt, Pad 1 klingt ueber seine eigene Note 70 (Spitze " + String (pk, 2) + ")");
        auto later = readState();
        r.check (later != nullptr && later->getStringAttribute ("file") == wavFile.getFullPathName()
                  && later->getChildByAttribute ("i", "0") != nullptr && later->getChildByAttribute ("i", "0")->getStringAttribute ("name") == "Host Kick",
                 "VST3: nach dem Laden speichern -> Datei und Pads unveraendert");
        r.check (later != nullptr && later->getIntAttribute ("stems") == 12 && later->getChildByAttribute ("i", "0")->getIntAttribute ("note") == 70,
                 "VST3: Stem-Auswahl und eigene Note wiederhergestellt");
        q->releaseResources();
        q = nullptr;
        dir.deleteRecursively();
    }
    return r.finish();
}
