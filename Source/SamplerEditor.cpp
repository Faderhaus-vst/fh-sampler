#include "SamplerEditor.h"
#include "KeyAnalyzer.h"
#include "PbI18n.h"
#include "DesignSystem.h"
#include <juce_audio_formats/juce_audio_formats.h>

using namespace juce;
using pb::tr;

namespace fhs
{
    namespace
    {
        //==============================================================================
        // Farben aus dem Entwurf
        struct Look
        {
            Colour bg, panel, well, line, text, muted, chipOn, accent, onAccent, wave, sel, track, knob;
        };

        const Look& colours()
        {
            static const Look dark { Colour (0xff131518), Colour (0xff1b1e22), Colour (0xff24282d), Colour (0xff2c3137),
                                        Colour (0xffeceef1), Colour (0xff9ba3ad), Colour (0xff3a4048), Colour (0xff3dd6c0),
                                        Colour (0xff0b1513), Colour (0xff0c0e10), Colour (0xffeceef1), Colour (0xff2c3137),
                                        Colour (0xff30353c) };
            static const Look light { Colour (0xfff2f3f5), Colour (0xffffffff), Colour (0xffe6e8ec), Colour (0xffd9dde2),
                                         Colour (0xff1b1e22), Colour (0xff59616b), Colour (0xffffffff), Colour (0xff0e8f7d),
                                         Colour (0xffffffff), Colour (0xff1b1e22), Colour (0xffffffff), Colour (0xffe1e4e8),
                                         Colour (0xffeef0f2) };
            return ds::isDark() ? dark : light;
        }

        const Colour padColours[numColours] { Colour (0xff3dd6c0), Colour (0xff5aa9ff), Colour (0xffa78bfa), Colour (0xfff472b6),
                                              Colour (0xffff8a65), Colour (0xfffbbf24), Colour (0xffa3e635), Colour (0xff67e8f9) };
        const Colour bandColours[numBands] { Colour (0xffe5484d), Colour (0xfff76b15), Colour (0xffffb224),
                                             Colour (0xffb5e655), Colour (0xff3dd6c0), Colour (0xff5eb8ff) };
        const Colour padInk (0xff101214);

        Font uiFont (float px, ds::Weight w = ds::Weight::semiBold) { return Font (ds::font (px, w)); }

        float textWidth (const Font& f, const String& s) { return GlyphArrangement::getStringWidth (f, s); }

        String localNumber (double v, int decimals)
        {
            const auto s = String (v, decimals);
            return pb::i18n::current() == pb::Language::german ? s.replaceCharacter ('.', ',') : s;
        }

        String signedInt (int v) { return v == 0 ? String (CharPointer_UTF8 ("\xc2\xb1" "0")) : (v > 0 ? "+" + String (v) : String (CharPointer_UTF8 ("\xe2\x88\x92")) + String (-v)); }

        Path iconPath (const char* svg)
        {
            return Drawable::parseSVGPath (svg);
        }

        void drawIcon (Graphics& g, const Path& p, Rectangle<float> r, Colour c, bool filled, float stroke = 2.0f)
        {
            if (p.isEmpty())
                return;
            const auto t = RectanglePlacement (RectanglePlacement::centred).getTransformToFit (Rectangle<float> (0, 0, 24, 24), r);
            g.setColour (c);
            if (filled)
                g.fillPath (p, t);
            else
                g.strokePath (p, PathStrokeType (stroke * t.getScaleFactor(), PathStrokeType::curved, PathStrokeType::rounded), t);
        }

        namespace icons
        {
            const char* play = "M7 4l13 8-13 8z";
            const char* stop = "M6 6h12v12H6z";
            const char* eject = "M12 4l8 10H4z M4 17h16v3H4z";
            const char* folder = "M3 7h6l2 2h10v10H3z";
            const char* chevron = "M6 9l6 6 6-6";
            const char* up = "M6 15l6-6 6 6";
            const char* down = "M6 9l6 6 6-6";
            const char* voice = "M12 3a3 3 0 0 1 3 3v5a3 3 0 0 1-6 0V6a3 3 0 0 1 3-3zM6 11a6 6 0 0 0 12 0M12 17v4";
            const char* melody = "M4 5h16v14H4zM9 5v9M15 5v9";
            const char* bass = "M5 19l9-9M14 4l6 6-3 3-6-6zM5 19l-1 1";
            const char* drums = "M4 10a8 3 0 0 0 16 0a8 3 0 0 0-16 0v6a8 3 0 0 0 16 0v-6";
            const char* hold = "M5 5v14M19 5v14M5 12h14";
            const char* oneShot = "M4 12h11M11 8l4 4-4 4M19 5v14";
            const char* through = "M5 5v14M5 12h15M16 8l4 4-4 4";
            const char* tempo = "M8 21h8l-3-17h-2zM12 15l6-8M6.5 21h11";
            const char* link = "M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1 1M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 0 0 5.7 5.7l1-1";
            const char* pencil = "M4 20h4L19 9l-4-4L4 16v4zM14 6l4 4";
            const char* close = "M6 6l12 12M18 6L6 18";
            const char* download = "M12 4v11M7 10l5 5 5-5M5 20h14";
        }

        void noFocus (Component& c)
        {
            c.setWantsKeyboardFocus (false);
            c.setMouseClickGrabsKeyboardFocus (false);
        }

        //==============================================================================
        /** Knopf im Stil des Entwurfs: Segment (Gruppe), Umriss, Akzent oder schlicht; Text und/oder Symbol. */
        class Chip : public Component, public SettableTooltipClient
        {
        public:
            enum class Style { segment, outline, accent, plain, toggle };

            Chip (Style s, std::function<String()> textFn, const char* icon = nullptr, bool filledIcon = false)
                : style (s), text (std::move (textFn)), filled (filledIcon)
            {
                if (icon != nullptr)
                    path = iconPath (icon);
                noFocus (*this);
            }

            void setIcon (const char* icon, bool fill) { path = iconPath (icon); filled = fill; repaint(); }
            void setOn (bool b)                        { if (on != b) { on = b; repaint(); } }
            bool isOn() const                          { return on; }
            void setTooltipKey (const String& k)       { tipKey = k; }
            String getTooltip() override               { return tipFn ? tipFn() : tipKey.isNotEmpty() ? tr (tipKey) : SettableTooltipClient::getTooltip(); }
            std::function<String()> tipFn;

            float preferredWidth (float h) const
            {
                const auto t = text ? text() : String();
                float w = 0.0f;
                if (t.isNotEmpty()) w += textWidth (uiFont (fontPx, weight), t) + 2.0f * padX;
                if (! path.isEmpty()) w += (t.isNotEmpty() ? 17.0f + 6.0f : h);
                return jmax (minW, w);
            }

            void paint (Graphics& g) override
            {
                const auto& c = colours();
                auto r = getLocalBounds().toFloat();
                Colour bg = Colours::transparentBlack, fg = c.text, border = Colours::transparentBlack;
                switch (style)
                {
                    case Style::segment: bg = on ? c.chipOn : Colours::transparentBlack; fg = on ? c.text : c.muted; break;
                    case Style::outline: border = c.line; fg = c.text; break;
                    case Style::toggle:  bg = on ? c.accent.withAlpha (0.13f) : Colours::transparentBlack; border = on ? c.accent : c.line; fg = c.text; break;
                    case Style::accent:  bg = on || true ? c.accent : c.well; fg = c.onAccent; break;
                    case Style::plain:   bg = c.well; fg = on ? c.text : c.muted; break;
                }
                if (style == Style::accent && ! on && accentOnlyWhenOn) { bg = c.well; fg = c.muted; }
                if (isMouseButtonDown() && isEnabled()) bg = bg.isTransparent() ? c.well : bg.brighter (0.08f);
                else if (isMouseOver() && isEnabled() && bg.isTransparent()) bg = c.well.withAlpha (0.6f);
                g.setOpacity (1.0f);
                if (! bg.isTransparent()) { g.setColour (bg); g.fillRoundedRectangle (r, radius); }
                if (! border.isTransparent()) { g.setColour (border); g.drawRoundedRectangle (r.reduced (0.5f), radius, 1.0f); }
                if (! isEnabled()) fg = fg.withAlpha (0.38f);

                const auto t = text ? text() : String();
                if (t.isEmpty())
                {
                    drawIcon (g, path, r.withSizeKeepingCentre (iconPx, iconPx), fg, filled);
                    return;
                }
                const auto f = uiFont (fontPx, weight);
                const float tw = textWidth (f, t);
                float x = r.getCentreX() - tw * 0.5f;
                if (! path.isEmpty())
                {
                    const float total = 15.0f + 6.0f + tw;
                    x = r.getCentreX() - total * 0.5f;
                    drawIcon (g, path, Rectangle<float> (x, r.getCentreY() - 7.5f, 15.0f, 15.0f), fg, filled, 2.2f);
                    x += 21.0f;
                }
                g.setColour (fg);
                g.setFont (f);
                g.drawText (t, Rectangle<float> (x, r.getY(), tw + 2.0f, r.getHeight()), Justification::centredLeft, false);
            }

            void mouseEnter (const MouseEvent&) override { repaint(); }
            void mouseExit (const MouseEvent&) override  { repaint(); }
            void mouseDown (const MouseEvent&) override  { repaint(); }
            void mouseUp (const MouseEvent& e) override
            {
                repaint();
                if (isEnabled() && getLocalBounds().contains (e.getPosition()) && ! e.mouseWasDraggedSinceMouseDown() && onClick)
                    onClick();
            }

            std::function<void()> onClick;
            Style style;
            std::function<String()> text;
            Path path;
            bool filled = false, on = false, accentOnlyWhenOn = false;
            float fontPx = 13.0f, padX = 12.0f, minW = 34.0f, radius = 6.0f, iconPx = 17.0f;
            ds::Weight weight = ds::Weight::semiBold;
            String tipKey;
        };

        /** Gruppe mit Mulde (Hintergrund well), Kinder nebeneinander. */
        class Group : public Component
        {
        public:
            void paint (Graphics& g) override
            {
                g.setColour (colours().well);
                g.fillRoundedRectangle (getLocalBounds().toFloat(), 8.0f);
            }
        };

        //==============================================================================
        /** Gemeinsamer Zustand der Teile: Sichtfenster der Wellenform (Samples der Datei). */
        struct View
        {
            double start = 0.0, end = 1.0;
            double span() const { return jmax (1.0, end - start); }
        };

        /** Wellenform-Spalte zusammenfassen: Min/Max und Farbband über einen Bereich von Blöcken. */
        struct Column { float lo = 0.0f, hi = 0.0f; int band = 0; };

        Column columnAt (const WaveSummary& w, double s0, double s1)
        {
            Column c;
            const int n = w.numBlocks();
            if (n == 0) return c;
            int b0 = jlimit (0, n - 1, (int) std::floor (s0 / WaveSummary::blockSize));
            int b1 = jlimit (b0, n - 1, (int) std::floor (jmax (s0, s1 - 1.0) / WaveSummary::blockSize));
            double wsum = 0.0, csum = 0.0;
            for (int b = b0; b <= b1; ++b)
            {
                c.lo = jmin (c.lo, w.lo[(size_t) b]);
                c.hi = jmax (c.hi, w.hi[(size_t) b]);
                const double e = w.energy[(size_t) b] + 1.0e-6;
                wsum += e; csum += e * w.centroid[(size_t) b];
            }
            c.band = jlimit (0, numBands - 1, (int) std::floor ((csum / wsum) * numBands));
            return c;
        }

        float wavePeak (const WaveSummary& w)
        {
            float p = 1.0e-4f;
            for (int i = 0; i < w.numBlocks(); ++i)
                p = jmax (p, w.hi[(size_t) i], -w.lo[(size_t) i]);
            return p;
        }

        void drawBands (Graphics& g, const WaveSummary& w, Rectangle<float> r, double s0, double s1, float peak, float alpha)
        {
            const int cols = (int) r.getWidth();
            if (cols <= 0 || s1 <= s0) return;
            const float mid = r.getCentreY(), half = r.getHeight() * 0.5f * 0.94f;
            for (int x = 0; x < cols; ++x)
            {
                const double a = s0 + (s1 - s0) * x / cols, b = s0 + (s1 - s0) * (x + 1) / cols;
                if (b <= 0.0) continue;
                const auto c = columnAt (w, jmax (0.0, a), b);
                const float top = mid - jmin (1.0f, c.hi / peak) * half;
                const float bot = mid - jmax (-1.0f, c.lo / peak) * half;
                g.setColour (bandColours[c.band].withAlpha (alpha));
                g.fillRect (r.getX() + x, top, 1.05f, jmax (1.0f, bot - top));
            }
        }
    }

    //==============================================================================
    class SamplerEditor::Content : public Component
    {
    public:
        class Header;
        class Overview;
        class Wave;
        class Strip;
        class Toolbar;
        class PadGrid;
        class Dialog;
        class Knob;
        class Stepper;

        explicit Content (SamplerProcessor&);
        ~Content() override;
        void paint (Graphics&) override {}
        void resized() override;
        void refresh();
        void tick();

        void openFileChooser();
        void openPadMenu (int pad, Rectangle<float> padArea);
        void toggleDialog();
        void fitView();
        void clampView();
        double fileLength() const { auto s = proc.getSource(); return s != nullptr ? (double) s->length() : 1.0; }

        SamplerProcessor& proc;
        View view;
        int lastVersion = -1;
        bool big = false, wasPlaying = false, stemsShown = false;
        std::unique_ptr<Header> header;
        std::unique_ptr<Overview> overview;
        std::unique_ptr<Wave> wave;
        std::unique_ptr<Strip> strip;
        std::unique_ptr<Toolbar> toolbar;
        std::unique_ptr<PadGrid> padGrid;
        std::unique_ptr<Dialog> dialog;
        std::unique_ptr<FileChooser> chooser;
        const void* lastSource = nullptr;
    };

    using Content = SamplerEditor::Content;

    //==============================================================================
    // Kopf
    class Content::Header : public Component
    {
    public:
        explicit Header (Content& c) : owner (c), proc (c.proc),
            play (Chip::Style::plain, nullptr, icons::play, true),
            eject (Chip::Style::plain, nullptr, icons::eject, true),
            load (Chip::Style::plain, nullptr, icons::folder, false),
            hold (Chip::Style::segment, nullptr, icons::hold),
            oneShot (Chip::Style::segment, nullptr, icons::oneShot),
            through (Chip::Style::segment, nullptr, icons::through),
            poly (Chip::Style::segment, [] { return tr ("label.poly"); }),
            mono (Chip::Style::segment, [] { return tr ("label.mono"); }),
            keyMode (Chip::Style::segment, [] { return String ("KEY"); }),
            detMode (Chip::Style::segment, [] { return String ("DETUNE"); }),
            keyUp (Chip::Style::segment, nullptr, icons::up),
            keyDown (Chip::Style::segment, nullptr, icons::down),
            sync (Chip::Style::accent, nullptr, icons::link)
        {
            for (auto* g : { &stems, &playback, &voicesGroup, &keyGroup, &tempoGroup })
                addAndMakeVisible (*g);
            play.radius = 8.0f; play.iconPx = 16.0f; play.setTooltipKey ("tip.play");
            play.onClick = [this] { proc.togglePreview(); };
            addAndMakeVisible (play);
            eject.radius = 5.0f; eject.iconPx = 12.0f; eject.setTooltipKey ("tip.eject");
            eject.onClick = [this] { proc.ejectFile(); };
            addAndMakeVisible (eject);
            load.radius = 5.0f; load.iconPx = 13.0f; load.setTooltipKey ("tip.load");
            load.onClick = [this] { owner.openFileChooser(); };
            addAndMakeVisible (load);

            const char* stemIcons[] { icons::voice, icons::melody, icons::bass, icons::drums };
            static const char* stemKeys[] { "tip.stemVoice", "tip.stemMelody", "tip.stemBass", "tip.stemDrums" };
            for (int i = 0; i < 4; ++i)
            {
                auto* s = stemChips.add (new Chip (Chip::Style::segment, nullptr, stemIcons[i]));
                s->setOn (true);
                const String key = stemKeys[i];
                s->tipFn = [this, key, i]
                {
                    if (! proc.stemsReady())
                        return proc.hasFile() ? tr ("tip.stemsBusy", roundToInt (proc.stemProgress() * 100.0f)) : tr ("tip.stemsNoFile");
                    auto t = tr (key) + " - " + tr ((proc.getStemMask() >> i) & 1 ? "tip.stemOn" : "tip.stemOff") + "\n" + stemStatus();
                    return t;
                };
                // Klick: Stem an/aus; sind die Stems noch klassisch, wird die KI-Trennung angestoßen (Modell ggf. laden)
                s->onClick = [this, i] { proc.setStemMask (proc.getStemMask() ^ (1 << i)); proc.requestAiStems(); refresh(); };
                stems.addAndMakeVisible (s);
            }
            hold.setTooltipKey ("tip.hold");     hold.onClick = [this] { setParam ("playMode", 0.0f); };
            oneShot.setTooltipKey ("tip.oneShot"); oneShot.onClick = [this] { setParam ("playMode", 1.0f); };
            through.setTooltipKey ("tip.through"); through.onClick = [this] { setParam ("playMode", 2.0f); };
            playback.addAndMakeVisible (hold); playback.addAndMakeVisible (oneShot); playback.addAndMakeVisible (through);
            for (auto* c : { &poly, &mono }) { c->fontPx = 11.0f; c->weight = ds::Weight::bold; c->padX = 9.0f; voicesGroup.addAndMakeVisible (c); }
            poly.setTooltipKey ("tip.poly"); poly.onClick = [this] { setParam ("voiceMode", 0.0f); };
            mono.setTooltipKey ("tip.mono"); mono.onClick = [this] { setParam ("voiceMode", 1.0f); };

            for (auto* c : { &keyMode, &detMode })
            {
                c->fontPx = 10.0f; c->weight = ds::Weight::bold; c->padX = 5.0f; c->minW = 10.0f; c->radius = 4.0f;
                c->style = Chip::Style::accent; c->accentOnlyWhenOn = true;
                keyGroup.addAndMakeVisible (c);
            }
            keyMode.setTooltipKey ("tip.key");    keyMode.onClick = [this] { keyIsKey = true; refresh(); };
            detMode.setTooltipKey ("tip.detune"); detMode.onClick = [this] { keyIsKey = false; refresh(); };
            for (auto* c : { &keyUp, &keyDown }) { c->iconPx = 12.0f; c->minW = 10.0f; keyGroup.addAndMakeVisible (c); }
            keyUp.setTooltipKey ("tip.keyUp");     keyUp.onClick = [this] { stepKey (+1); };
            keyDown.setTooltipKey ("tip.keyDown"); keyDown.onClick = [this] { stepKey (-1); };
            sync.setTooltipKey ("tip.sync"); sync.accentOnlyWhenOn = true;
            sync.onClick = [this] { setParam ("sync", proc.isSynced() ? 0.0f : 1.0f); };
            tempoGroup.addAndMakeVisible (sync);
            refresh();
        }

        /** Zustand der Trennung als Text (Tooltip und Hinweis neben den Knöpfen). */
        String stemStatus() const
        {
            switch (proc.stemPhase())
            {
                case 3: return tr ("label.stemsDownload", roundToInt (proc.modelDownloadProgress() * 100.0f));
                case 2: return tr ("label.stemsAiBusy", roundToInt (proc.stemProgress() * 100.0f));
                case 1: return tr ("label.stemsClassicBusy", roundToInt (proc.stemProgress() * 100.0f));
                case 4: return tr ("label.stemsCache");
                default: break;
            }
            if (proc.getStemError().isNotEmpty() && proc.stemQuality() < 2)
                return tr (proc.getStemError());
            return proc.stemQuality() == 2 ? tr ("label.stemsAi") : proc.stemQuality() == 1 ? tr ("label.stemsClassic") : String();
        }

        void setParam (const String& id, float plain)
        {
            if (auto* p = proc.params.getParameter (id))
            {
                p->beginChangeGesture();
                p->setValueNotifyingHost (p->convertTo0to1 (plain));
                p->endChangeGesture();
            }
            refresh();
        }
        float param (const String& id) const { return proc.params.getRawParameterValue (id)->load(); }

        void stepKey (int d)
        {
            if (keyIsKey) setParam ("key", jlimit (-12.0f, 12.0f, param ("key") + d));
            else          setParam ("detune", jlimit (-50.0f, 50.0f, param ("detune") + d));
        }

        void refresh()
        {
            play.setIcon (proc.isPreviewing() ? icons::stop : icons::play, true);
            play.setEnabled (proc.hasFile());
            eject.setEnabled (proc.hasFile() || proc.isLoading());
            const int pm = (int) std::lround (param ("playMode"));
            hold.setOn (pm == 0); oneShot.setOn (pm == 1); through.setOn (pm == 2);
            for (int i = 0; i < 4; ++i)
            {
                stemChips[i]->setEnabled (proc.stemsReady());
                stemChips[i]->setOn (! proc.stemsReady() || ((proc.getStemMask() >> i) & 1));
            }
            poly.setOn (param ("voiceMode") < 0.5f); mono.setOn (param ("voiceMode") > 0.5f);
            keyMode.setOn (keyIsKey); detMode.setOn (! keyIsKey);
            sync.setOn (proc.isSynced());
            repaint();
        }

        String analysisText() const
        {
            if (proc.isLoading()) return tr ("label.analysing");
            if (! proc.hasFile()) return {};
            const auto secs = proc.getSource()->seconds();
            const int m = (int) secs / 60, s = (int) secs % 60;
            const String dot (CharPointer_UTF8 (" \xc2\xb7 "));
            return keyName (proc.getFileKey()) + dot + localNumber (proc.getGrid().bpm, 1) + " BPM"
                 + dot + String (m) + ":" + String (s).paddedLeft ('0', 2);
        }

        Rectangle<float> analysisArea() const { return { nameX, 30.0f, jmax (60.0f, textWidth (uiFont (12.0f), analysisText()) + 18.0f), 18.0f }; }

        void paint (Graphics& g) override
        {
            const auto& c = colours();
            g.setColour (c.panel);
            g.fillRect (getLocalBounds());
            g.setColour (c.line);
            g.fillRect (0, getHeight() - 1, getWidth(), 1);

            // FH Sampler
            auto f = uiFont (17.0f, ds::Weight::bold);
            g.setFont (uiFont (17.0f, ds::Weight::semiBold));
            g.setColour (c.muted);
            g.drawText ("FH ", 18, 0, 40, 56, Justification::centredLeft);
            const float fhW = textWidth (uiFont (17.0f, ds::Weight::semiBold), "FH ");
            g.setFont (f);
            g.setColour (c.text);
            g.drawText ("Sampler", 18 + (int) fhW, 0, 90, 56, Justification::centredLeft);

            // Datei
            if (proc.hasFile() || proc.isLoading())
            {
                const auto name = proc.isLoading() ? tr ("label.loading") : proc.getSource()->name;
                g.setFont (uiFont (14.0f));
                g.setColour (c.text);
                g.drawText (name, (int) nameX, 9, (int) nameW, 20, Justification::centredLeft, true);
                const auto t = analysisText();
                const auto ar = analysisArea();
                if (dialogHover && proc.hasFile())
                {
                    g.setColour (c.well);
                    g.fillRoundedRectangle (ar.expanded (3.0f, 0.0f), 4.0f);
                }
                g.setFont (uiFont (12.0f, ds::Weight::regular));
                g.setColour (c.muted);
                g.drawText (t, ar.withTrimmedRight (14.0f), Justification::centredLeft, false);
                if (proc.hasFile())
                    drawIcon (g, iconPath (icons::chevron), Rectangle<float> (ar.getRight() - 12.0f, ar.getCentreY() - 5.0f, 10.0f, 10.0f), c.muted, false, 3.0f);
            }
            else
            {
                g.setFont (uiFont (14.0f));
                g.setColour (c.muted);
                g.drawText (proc.getLastError().isNotEmpty() ? tr (proc.getLastError()) : tr ("label.noFile"),
                            (int) nameX, 0, 400, 56, Justification::centredLeft, true);
            }

        }

        void paintOverChildren (Graphics& g) override
        {
            const auto& c = colours();
            // Fortschritt (dünner Balken unter den Stem-Knöpfen): erst Modell laden, dann trennen
            const int phase = proc.stemPhase();
            if (proc.hasFile() && phase != 0 && phase != 4)
            {
                const auto sb = stems.getBounds().toFloat();
                const auto bar = Rectangle<float> (sb.getX() + 6.0f, sb.getBottom() - 4.0f, sb.getWidth() - 12.0f, 2.0f);
                const float p = phase == 3 ? proc.modelDownloadProgress() : proc.stemProgress();
                g.setColour (c.line);
                g.fillRoundedRectangle (bar, 1.0f);
                g.setColour (phase == 1 ? c.muted : c.accent);
                g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * jlimit (0.0f, 1.0f, p)), 1.0f);
            }
            // Kennzeichnung links der Stem-Knöpfe: KI / KLASSISCH / Fortschritt
            if (proc.hasFile())
            {
                String tag;
                Colour col = c.muted;
                switch (phase)
                {
                    case 3: tag = tr ("tag.stemsDownload", roundToInt (proc.modelDownloadProgress() * 100.0f)); col = c.accent; break;
                    case 2: tag = tr ("tag.stemsAiBusy", roundToInt (proc.stemProgress() * 100.0f)); col = c.accent; break;
                    default:
                        if (proc.stemQuality() == 2) { tag = tr ("tag.stemsAi"); col = c.accent; }
                        else if (proc.stemQuality() == 1) tag = tr ("tag.stemsClassic");
                        break;
                }
                if (tag.isNotEmpty())
                {
                    g.setFont (uiFont (10.0f, ds::Weight::bold));
                    g.setColour (col);
                    g.drawText (tag, stems.getX() - 96, stems.getY(), 90, stems.getHeight(), Justification::centredRight, false);
                }
            }

            // KEY-Anzeige (über den Mulden der Gruppen)
            auto kb = keyValueArea;
            String main, sub;
            if (keyIsKey)
            {
                const int shift = (int) param ("key");
                const int fk = proc.getFileKey();
                main = fk >= 0 ? keyName (keyfind::makeKey (keyfind::tonicOf (fk) + shift, keyfind::isMinor (fk))) : String ("-");
                sub = signedInt (shift);
            }
            else
            {
                main = signedInt ((int) param ("detune"));
                sub = "ct";
            }
            const auto mf = uiFont (14.0f, ds::Weight::bold), sf = uiFont (12.0f, ds::Weight::bold);
            const float mw = textWidth (mf, main), sw = textWidth (sf, sub);
            float x = kb.getCentreX() - (mw + 4.0f + sw) * 0.5f;
            g.setFont (mf); g.setColour (c.text);
            g.drawText (main, Rectangle<float> (x, kb.getY(), mw + 1.0f, kb.getHeight()), Justification::centredLeft, false);
            g.setFont (sf); g.setColour (c.accent);
            g.drawText (sub, Rectangle<float> (x + mw + 4.0f, kb.getY() + 1.0f, sw + 1.0f, kb.getHeight()), Justification::centredLeft, false);

            // Tempo
            drawIcon (g, iconPath (icons::tempo), tempoIconArea, c.muted, false);
            const double hb = proc.getHostBpm();
            g.setFont (uiFont (14.0f, ds::Weight::bold));
            g.setColour (c.text);
            g.drawText (hb > 1.0 ? localNumber (hb, 1) : String ("-"), tempoValueArea, Justification::centred, false);
        }

        void resized() override
        {
            // von rechts nach links wie im Entwurf
            const int h = 38, y = 9;
            int right = getWidth() - 18;
            tempoGroup.setBounds (right - 118, y, 118, h); right -= 118 + 10;
            sync.setBounds (tempoGroup.getWidth() - 37, 3, 34, 32);
            tempoIconArea = Rectangle<float> ((float) tempoGroup.getX() + 4.0f, (float) y + 10.5f, 28.0f, 17.0f).withSizeKeepingCentre (17.0f, 17.0f);
            tempoValueArea = Rectangle<float> ((float) tempoGroup.getX() + 32.0f, (float) y, 46.0f, (float) h);

            keyGroup.setBounds (right - 150, y, 150, h); right -= 150 + 10;
            keyMode.setBounds (7, 4, 40, 15);
            detMode.setBounds (7, 20, 46, 15);
            keyUp.setBounds (keyGroup.getWidth() - 28, 3, 24, 16);
            keyDown.setBounds (keyGroup.getWidth() - 28, 19, 24, 16);
            keyValueArea = Rectangle<float> ((float) keyGroup.getX() + 56.0f, (float) y, 64.0f, (float) h);

            const int pw = (int) poly.preferredWidth (32), mw2 = (int) mono.preferredWidth (32);
            voicesGroup.setBounds (right - (pw + mw2 + 8), y, pw + mw2 + 8, h); right -= voicesGroup.getWidth() + 10;
            poly.setBounds (3, 3, pw, 32); mono.setBounds (5 + pw, 3, mw2, 32);
            playback.setBounds (right - 112, y, 112, h); right -= 112 + 10;
            hold.setBounds (3, 3, 34, 32); oneShot.setBounds (39, 3, 34, 32); through.setBounds (75, 3, 34, 32);
            stems.setBounds (right - 148, y, 148, h); right -= 148 + 10;
            for (int i = 0; i < 4; ++i) stemChips[i]->setBounds (3 + i * 36, 3, 34, 32);

            const int titleRight = 18 + (int) (textWidth (uiFont (17.0f, ds::Weight::semiBold), "FH ") + textWidth (uiFont (17.0f, ds::Weight::bold), "Sampler")) + 16;
            play.setBounds (titleRight, 9, 38, 38);
            nameX = (float) play.getRight() + 14.0f;
            const float nameTextW = proc.hasFile() ? textWidth (uiFont (14.0f), proc.getSource()->name) : 120.0f;
            nameW = jmin (nameTextW + 4.0f, (float) (right - 70) - nameX);
            eject.setBounds ((int) (nameX + nameW + 6.0f), 8, 22, 22);
            load.setBounds (eject.getRight() + 4, 8, 22, 22);
            if (! (proc.hasFile() || proc.isLoading()))
            {
                eject.setVisible (false);
                load.setBounds ((int) nameX + (int) textWidth (uiFont (14.0f), tr ("label.noFile")) + 10, 17, 22, 22);
            }
            else
                eject.setVisible (true);
        }

        void mouseMove (const MouseEvent& e) override
        {
            const bool h = proc.hasFile() && analysisArea().contains (e.position);
            if (h != dialogHover) { dialogHover = h; repaint(); }
            setMouseCursor (h ? MouseCursor::PointingHandCursor : MouseCursor::NormalCursor);
        }
        void mouseExit (const MouseEvent&) override { if (dialogHover) { dialogHover = false; repaint(); } }
        void mouseUp (const MouseEvent& e) override
        {
            if (proc.hasFile() && analysisArea().contains (e.position))
                owner.toggleDialog();
        }
        void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
        {
            if (keyGroup.getBounds().contains (e.getPosition()))
                stepKey (w.deltaY > 0 ? 1 : -1);
        }

        Content& owner;
        SamplerProcessor& proc;
        Chip play, eject, load, hold, oneShot, through, poly, mono, keyMode, detMode, keyUp, keyDown, sync;
        OwnedArray<Chip> stemChips;
        Group stems, playback, voicesGroup, keyGroup, tempoGroup;
        bool keyIsKey = true, dialogHover = false;
        float nameX = 0.0f, nameW = 100.0f;
        Rectangle<float> keyValueArea, tempoIconArea, tempoValueArea;
    };

    //==============================================================================
    // Übersicht: ganze Datei, Pad-Marken, Sichtfenster
    class Content::Overview : public Component
    {
    public:
        explicit Overview (Content& c) : owner (c), proc (c.proc) {}

        void paint (Graphics& g) override
        {
            const auto& c = colours();
            const auto r = getLocalBounds().toFloat();
            g.setColour (c.wave);
            g.fillRoundedRectangle (r, 6.0f);
            const auto* an = proc.getAnalysis();
            if (an == nullptr)
                return;
            Graphics::ScopedSaveState s (g);
            Path clip; clip.addRoundedRectangle (r, 6.0f);
            g.reduceClipRegion (clip);
            const auto mix = proc.getMixWave();
            const WaveSummary& shown = mix != nullptr ? *mix : an->wave;
            if (cache.getWidth() != getWidth() || cacheFor != &shown)
            {
                cache = Image (Image::ARGB, jmax (1, getWidth()), jmax (1, getHeight()), true);
                Graphics cg (cache);
                drawBands (cg, shown, r, 0.0, (double) an->length, wavePeak (an->wave), 0.8f);
                cacheFor = &shown;
                cacheHold = mix;
            }
            g.drawImageAt (cache, 0, 0);
            const double len = (double) std::max<int64> (1, an->length);
            for (int i = 0; i < proc.numPads(); ++i)
            {
                const auto& p = proc.getPad (i);
                if (p.length() <= 0) continue;
                g.setColour (padColours[p.colour]);
                g.fillRect ((float) (p.start / len * r.getWidth()), 0.0f, 3.0f, 6.0f);
            }
            const float x0 = (float) (owner.view.start / len * r.getWidth()), x1 = (float) (owner.view.end / len * r.getWidth());
            const auto sel = Rectangle<float> (x0, 0.0f, jmax (6.0f, x1 - x0), r.getHeight());
            g.setColour (Colours::white.withAlpha (0.06f));
            g.fillRoundedRectangle (sel, 4.0f);
            g.setColour (Colour (0xffeceef1));
            g.drawRoundedRectangle (sel.reduced (0.75f), 4.0f, 1.5f);
        }

        void mouseDown (const MouseEvent& e) override { grabOffset = 0.0; const double s = sampleAt (e.position.x); if (s < owner.view.start || s > owner.view.end) centreOn (s); grabOffset = sampleAt (e.position.x) - owner.view.start; }
        void mouseDrag (const MouseEvent& e) override
        {
            const double span = owner.view.span();
            owner.view.start = sampleAt (e.position.x) - grabOffset;
            owner.view.end = owner.view.start + span;
            owner.clampView();
            owner.repaint();
        }
        void mouseDoubleClick (const MouseEvent&) override { owner.fitView(); owner.repaint(); }

        double sampleAt (float x) const { return x / jmax (1, getWidth()) * owner.fileLength(); }
        void centreOn (double s)
        {
            const double span = owner.view.span();
            owner.view.start = s - span * 0.5;
            owner.view.end = owner.view.start + span;
            owner.clampView();
            owner.repaint();
        }

        Content& owner;
        SamplerProcessor& proc;
        Image cache;
        const void* cacheFor = nullptr;
        std::shared_ptr<const WaveSummary> cacheHold;
        double grabOffset = 0.0;
    };

    //==============================================================================
    // Große Wellenform mit Taktraster, Schnitten, Playhead
    class Content::Wave : public Component, public SettableTooltipClient
    {
    public:
        explicit Wave (Content& c) : owner (c), proc (c.proc)
        {
            setName ("wave");
            noFocus (*this);
            loadButton = std::make_unique<Chip> (Chip::Style::accent, [] { return tr ("label.loadFile"); }, icons::folder);
            loadButton->onClick = [this] { owner.openFileChooser(); };
            addChildComponent (*loadButton);
        }

        float xFor (double s) const  { return (float) ((s - owner.view.start) / owner.view.span() * getWidth()); }
        double sampleAt (float x) const { return owner.view.start + x / jmax (1, getWidth()) * owner.view.span(); }

        /** Taktanfänge im Sichtfenster - immer aus dem Raster der Datei (Original-BPM), nie aus dem Projekttempo. */
        Array<double> visibleBars (int* firstIndex = nullptr) const
        {
            Array<double> out;
            const auto& g = proc.getGrid();
            if (! g.valid() || ! proc.hasFile()) return out;
            int i = jmax (0, g.barIndexAt (owner.view.start));
            if (firstIndex != nullptr) *firstIndex = i;
            for (; g.barStart (i) <= owner.view.end && out.size() < 4000; ++i)
                if (g.barStart (i) >= owner.view.start - 1.0)
                    out.add (g.barStart (i));
                else if (firstIndex != nullptr)
                    *firstIndex = i + 1;
            return out;
        }

        void resized() override { loadButton->setBounds (getLocalBounds().withSizeKeepingCentre (150, 36).translated (0, 26)); }

        void paint (Graphics& g) override
        {
            const auto& c = colours();
            const auto r = getLocalBounds().toFloat();
            g.setColour (c.wave);
            g.fillRoundedRectangle (r, 10.0f);
            const auto* an = proc.getAnalysis();
            loadButton->setVisible (an == nullptr && ! proc.isLoading());
            if (an == nullptr)
            {
                g.setColour (Colour (0xff9ba3ad));
                g.setFont (uiFont (15.0f));
                g.drawText (proc.isLoading() ? tr ("label.analysing") : tr ("label.dropHere"), getLocalBounds().translated (0, -22), Justification::centred);
                return;
            }
            Graphics::ScopedSaveState s (g);
            Path clip; clip.addRoundedRectangle (r, 10.0f);
            g.reduceClipRegion (clip);

            const auto& grid = proc.getGrid();
            const float w = r.getWidth(), h = r.getHeight();
            int playPad = -1;
            const double play = proc.getPlayPosition (playPad);
            const bool playing = play >= 0.0;

            // aktueller Takt
            if (playing && grid.valid())
            {
                const int bi = grid.barIndexAt (play);
                const float a = xFor (grid.barStart (bi)), b = xFor (grid.barStart (bi + 1));
                g.setColour (Colours::white.withAlpha (0.07f));
                g.fillRect (a, 0.0f, b - a, h);
            }

            // Raster: Schläge fein, Takte kräftig
            int firstBar = 0;
            const auto bars = visibleBars (&firstBar);
            if (grid.valid())
            {
                const float beatPx = (float) (grid.beatLength() / owner.view.span() * w);
                if (beatPx > 5.0f)
                {
                    g.setColour (Colours::white.withAlpha (0.06f));
                    const int b0 = (int) std::floor ((owner.view.start - grid.offset) / grid.beatLength());
                    for (int b = jmax (0, b0); ; ++b)
                    {
                        const double s2 = grid.offset + b * grid.beatLength();
                        if (s2 > owner.view.end) break;
                        if (b % grid.beatsPerBar != 0) g.fillRect (xFor (s2), 0.0f, 1.0f, h);
                    }
                }
                const float barPx = (float) (grid.barLength() / owner.view.span() * w);
                const int every = barPx >= 26.0f ? 1 : (int) std::pow (2.0, std::ceil (std::log2 (26.0 / jmax (0.1f, barPx))));
                for (int k = 0; k < bars.size(); ++k)
                    if ((firstBar + k) % every == 0)
                    {
                        g.setColour (Colours::white.withAlpha (0.22f));
                        g.fillRect (xFor (bars[k]), 0.0f, 2.0f, h);
                    }
            }

            // Schnitte (Pads der Bank)
            const int sel = proc.getSelectedPad();
            for (int i = 0; i < proc.numPads(); ++i)
            {
                const auto& p = proc.getPad (i);
                if (p.length() <= 0 || p.end < owner.view.start || p.start > owner.view.end) continue;
                const float x0 = xFor ((double) p.start), x1 = xFor ((double) p.end);
                if (i == sel)
                {
                    g.setColour (Colours::white.withAlpha (0.12f));
                    g.fillRect (x0, 0.0f, x1 - x0, h);
                }
                g.setColour (padColours[p.colour]);
                g.fillRect (x0, 0.0f, 2.0f, h);
                const auto label = String (i + 1);
                const auto f = uiFont (12.0f, ds::Weight::bold);
                const float lw = jmax (22.0f, textWidth (f, label) + 10.0f);
                Path tab;
                tab.addRoundedRectangle (x0, 0.0f, lw, 22.0f, 6.0f, 6.0f, false, false, false, true);
                g.fillPath (tab);
                g.setColour (padInk);
                g.setFont (f);
                g.drawText (label, Rectangle<float> (x0, 0.0f, lw, 22.0f), Justification::centred, false);
            }

            // Wellenform
            {
                // Stems aus: die Wellenform zeigt die Mischung (gleiche Skala wie das Original)
                const auto mix = proc.getMixWave();
                drawBands (g, mix != nullptr ? *mix : an->wave, r, owner.view.start, owner.view.end, wavePeak (an->wave), 1.0f);
            }

            // gespielter Teil abgedunkelt
            if (playing)
            {
                double from = 0.0;
                if (playPad >= 0)
                {
                    const auto& p = proc.getPad (playPad);
                    from = p.reverse ? (double) p.end : (double) p.start;
                }
                const float a = xFor (jmin (from, play)), b = xFor (jmax (from, play));
                g.setColour (Colour (10, 12, 14).withAlpha (0.42f));
                g.fillRect (a, 0.0f, b - a, h);
            }

            // Taktnummern (klein, unten), aktueller Takt hervorgehoben
            if (grid.valid())
            {
                const float barPx = (float) (grid.barLength() / owner.view.span() * w);
                const int every = barPx >= 26.0f ? 1 : (int) std::pow (2.0, std::ceil (std::log2 (26.0 / jmax (0.1f, barPx))));
                const int current = playing ? grid.barIndexAt (play) : -100000;
                for (int k = 0; k < bars.size(); ++k)
                {
                    const int idx = firstBar + k;
                    if (idx % every != 0) continue;
                    const bool cur = idx == current;
                    g.setFont (uiFont (11.0f, cur ? ds::Weight::bold : ds::Weight::medium));
                    g.setColour (cur ? Colour (0xff3dd6c0) : Colour (0xffeceef1).withAlpha (0.45f));
                    g.drawText (String (idx + 1), Rectangle<float> (xFor (bars[k]) + 6.0f, h - 21.0f, 40.0f, 16.0f), Justification::centredLeft, false);
                }
            }

            // Playhead
            if (playing)
            {
                const float x = xFor (play);
                g.setColour (Colours::white.withAlpha (0.25f));
                g.fillRect (x - 3.0f, 0.0f, 8.0f, h);
                g.setColour (Colours::white);
                g.fillRect (x, 0.0f, 2.0f, h);
                Path tri; tri.addTriangle (x - 6.0f, 0.0f, x + 8.0f, 0.0f, x + 1.0f, 9.0f);
                g.fillPath (tri);
            }

            // Griffe des gewählten Ausschnitts
            const auto& sp = proc.getPad (sel);
            if (sp.length() > 0)
            {
                g.setColour (c.sel);
                Path a, b;
                a.addRoundedRectangle (xFor ((double) sp.start), h - 16.0f, 12.0f, 16.0f, 4.0f, 4.0f, false, true, false, false);
                b.addRoundedRectangle (xFor ((double) sp.end) - 12.0f, h - 16.0f, 12.0f, 16.0f, 4.0f, 4.0f, true, false, false, false);
                g.fillPath (a); g.fillPath (b);
            }

            if (snapping)
            {
                g.setFont (uiFont (11.0f, ds::Weight::bold));
                g.setColour (Colour (0xff3dd6c0));
                g.drawText (tr ("label.snapBar"), getLocalBounds().reduced (10, 6), Justification::topRight, false);
            }
        }

        //==========================================================================
        enum class Drag { none, start, end };

        /** Was unter der Maus liegt: Griff/Linie eines Pads. */
        Drag hit (Point<float> p, int& pad) const
        {
            pad = -1;
            if (! proc.hasFile()) return Drag::none;
            const int sel = proc.getSelectedPad();
            const auto& sp = proc.getPad (sel);
            if (sp.length() > 0 && p.y > getHeight() - 18.0f)
            {
                if (std::abs (p.x - (xFor ((double) sp.start) + 6.0f)) <= 8.0f) { pad = sel; return Drag::start; }
                if (std::abs (p.x - (xFor ((double) sp.end) - 6.0f)) <= 8.0f)   { pad = sel; return Drag::end; }
            }
            // Schnitt-Linien (Anfang jedes Pads); das gewählte zuerst
            float best = 6.0f;
            Drag kind = Drag::none;
            for (int k = 0; k < proc.numPads(); ++k)
            {
                const int i = (sel + k) % proc.numPads();
                const auto& pd = proc.getPad (i);
                if (pd.length() <= 0) continue;
                const float d = std::abs (p.x - xFor ((double) pd.start));
                if (d < best) { best = d; pad = i; kind = Drag::start; }
            }
            if (kind == Drag::none && sp.length() > 0 && std::abs (p.x - xFor ((double) sp.end)) < 6.0f)
            {
                pad = sel;
                kind = Drag::end;
            }
            return kind;
        }

        void mouseMove (const MouseEvent& e) override
        {
            int pad;
            setMouseCursor (hit (e.position, pad) != Drag::none ? MouseCursor::LeftRightResizeCursor : MouseCursor::NormalCursor);
        }

        void mouseDown (const MouseEvent& e) override
        {
            dragging = hit (e.position, dragPad);
            if (dragging != Drag::none)
            {
                proc.setSelectedPad (dragPad);
                return;
            }
            // Klick in einen Ausschnitt: Pad wählen (das kürzeste, falls sie sich überlappen)
            const double s = sampleAt (e.position.x);
            int best = -1;
            int64 bestLen = std::numeric_limits<int64>::max();
            for (int i = 0; i < proc.numPads(); ++i)
            {
                const auto& p = proc.getPad (i);
                if (p.length() > 0 && s >= (double) p.start && s < (double) p.end && p.length() < bestLen) { best = i; bestLen = p.length(); }
            }
            if (best >= 0) proc.setSelectedPad (best);
            owner.refresh();
        }

        void mouseDrag (const MouseEvent& e) override
        {
            if (dragging == Drag::none || dragPad < 0) return;
            // Strg gedrückt: auf den nächsten Takt (Raster der Datei), sonst frei
            const bool snap = e.mods.isCtrlDown() || e.mods.isCommandDown();
            snapping = snap;
            const auto& p = proc.getPad (dragPad);
            const double s = sampleAt (e.position.x);
            const auto len = (int64) owner.fileLength();
            if (dragging == Drag::start)
                proc.setPadStart (dragPad, dragTarget (s, snap, proc.getGrid(), 0, std::max<int64> (0, p.end - 16)));
            else
                proc.setPadEnd (dragPad, dragTarget (s, snap, proc.getGrid(), p.start + 16, len));
            owner.refresh();
        }

        void mouseUp (const MouseEvent&) override { dragging = Drag::none; snapping = false; repaint(); }

        void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& wd) override
        {
            if (! proc.hasFile()) return;
            const float d = (std::abs (wd.deltaX) > std::abs (wd.deltaY) ? 0.0f : wd.deltaY);
            if (e.mods.isShiftDown() || std::abs (wd.deltaX) > std::abs (wd.deltaY))
            {
                const double shift = owner.view.span() * (std::abs (wd.deltaX) > 0 ? -wd.deltaX : -wd.deltaY) * 0.5;
                owner.view.start += shift; owner.view.end += shift;
            }
            else
            {
                const double anchor = sampleAt (e.position.x);
                const double f = std::pow (0.8, d * 4.0);
                const double span = jlimit (256.0, owner.fileLength() * 1.0, owner.view.span() * f);
                const double rel = (anchor - owner.view.start) / owner.view.span();
                owner.view.start = anchor - rel * span;
                owner.view.end = owner.view.start + span;
            }
            owner.clampView();
            owner.repaint();
        }
        void mouseDoubleClick (const MouseEvent&) override { owner.fitView(); owner.repaint(); }

        Content& owner;
        SamplerProcessor& proc;
        Drag dragging = Drag::none;
        int dragPad = -1;
        bool snapping = false;
        std::unique_ptr<Chip> loadButton;
    };

    //==============================================================================
    /** Drehregler wie im Entwurf (Bogen 270°, Akzent-Füllung). Ziehen hoch/runter, Doppelklick = Standard. */
    class Content::Knob : public Component, public SettableTooltipClient
    {
    public:
        Knob (String labelKey, std::function<float()> get, std::function<void (float)> set, std::function<String()> textFn, float defaultValue)
            : key (std::move (labelKey)), getter (std::move (get)), setter (std::move (set)), text (std::move (textFn)), def (defaultValue)
        {
            noFocus (*this);
        }
        void paint (Graphics& g) override
        {
            const auto& c = colours();
            const float cx = getWidth() * 0.5f, cy = 22.0f, rad = 17.0f;
            const float a0 = MathConstants<float>::pi * 1.25f, span = MathConstants<float>::pi * 1.5f;
            Path track; track.addCentredArc (cx, cy, rad, rad, 0.0f, -span * 0.5f, span * 0.5f, true);
            g.setColour (c.track);
            g.strokePath (track, PathStrokeType (4.0f, PathStrokeType::curved, PathStrokeType::rounded));
            const float v = jlimit (0.0f, 1.0f, getter());
            if (v > 0.002f)
            {
                Path fill; fill.addCentredArc (cx, cy, rad, rad, 0.0f, -span * 0.5f, -span * 0.5f + span * v, true);
                g.setColour (isEnabled() ? c.accent : c.muted);
                g.strokePath (fill, PathStrokeType (4.0f, PathStrokeType::curved, PathStrokeType::rounded));
            }
            ignoreUnused (a0);
            g.setColour (c.knob);
            g.fillEllipse (cx - 11.0f, cy - 11.0f, 22.0f, 22.0f);
            g.setFont (uiFont (11.0f));
            g.setColour (c.muted);
            g.drawText (tr (key), 0, 48, getWidth(), 14, Justification::centred, false);
            g.setFont (uiFont (12.0f));
            g.setColour (c.text);
            g.drawText (text(), 0, 63, getWidth(), 16, Justification::centred, false);
        }
        void mouseDown (const MouseEvent&) override { startValue = getter(); }
        void mouseDrag (const MouseEvent& e) override
        {
            const float sens = e.mods.isShiftDown() ? 1000.0f : 200.0f;
            setter (jlimit (0.0f, 1.0f, startValue - e.getDistanceFromDragStartY() / sens));
            repaint();
        }
        void mouseDoubleClick (const MouseEvent&) override { setter (def); repaint(); }
        void mouseWheelMove (const MouseEvent&, const MouseWheelDetails& w) override { setter (jlimit (0.0f, 1.0f, getter() + w.deltaY * 0.05f)); repaint(); }

        String key;
        std::function<float()> getter;
        std::function<void (float)> setter;
        std::function<String()> text;
        float def, startValue = 0.0f;
    };

    /** −/+ mit Wert (Tonhöhe Pad, Tempo). Mausrad und Ziehen gehen auch. */
    class Content::Stepper : public Component
    {
    public:
        Stepper (String labelKey, std::function<void (int)> stepFn, std::function<String()> textFn)
            : key (std::move (labelKey)), step (std::move (stepFn)), text (std::move (textFn))
        {
            noFocus (*this);
        }
        void paint (Graphics& g) override
        {
            const auto& c = colours();
            const auto box = Rectangle<float> (0.0f, 0.0f, (float) getWidth(), 36.0f);
            g.setColour (c.well);
            g.fillRoundedRectangle (box, 8.0f);
            g.setColour (c.muted);
            g.setFont (uiFont (16.0f, ds::Weight::regular));
            g.drawText (CharPointer_UTF8 ("\xe2\x88\x92"), box.withWidth (30.0f), Justification::centred, false);
            g.drawText ("+", box.withLeft (box.getRight() - 30.0f), Justification::centred, false);
            g.setColour (c.text);
            g.setFont (uiFont (15.0f, ds::Weight::bold));
            g.drawText (text(), box.reduced (30.0f, 0.0f), Justification::centred, false);
            g.setFont (uiFont (11.0f));
            g.setColour (c.muted);
            g.drawText (tr (key), 0, 42, getWidth(), 14, Justification::centred, false);
        }
        void mouseDown (const MouseEvent& e) override
        {
            dragAcc = 0;
            if (e.position.y > 36.0f) return;
            if (e.position.x < 30.0f) step (-1);
            else if (e.position.x > getWidth() - 30.0f) step (+1);
            repaint();
        }
        void mouseDrag (const MouseEvent& e) override
        {
            if (e.mouseDownPosition.x < 30.0f || e.mouseDownPosition.x > getWidth() - 30.0f) return;
            const int target = -e.getDistanceFromDragStartY() / 6;
            while (dragAcc < target) { step (+1); ++dragAcc; }
            while (dragAcc > target) { step (-1); --dragAcc; }
            repaint();
        }
        void mouseWheelMove (const MouseEvent&, const MouseWheelDetails& w) override { step (w.deltaY > 0 ? 1 : -1); repaint(); }

        String key;
        std::function<void (int)> step;
        std::function<String()> text;
        int dragAcc = 0;
    };

    //==============================================================================
    // Pad-Leiste
    class Content::Strip : public Component
    {
    public:
        explicit Strip (Content& c) : owner (c), proc (c.proc),
            reverse (Chip::Style::toggle, [] { return tr ("label.reverse"); }),
            keep (Chip::Style::toggle, [] { return tr ("label.keepTempo"); })
        {
            knobs.add (new Knob ("label.level",
                [this] { return (pad().levelDb + 60.0f) / 66.0f; },
                [this] (float v) { auto p = pad(); p.levelDb = v * 66.0f - 60.0f; if (std::abs (p.levelDb) < 0.4f) p.levelDb = 0.0f; set (p); },
                [this] { return pad().levelDb <= -59.9f ? String ("-inf dB") : localNumber (pad().levelDb, 1).replace ("-", CharPointer_UTF8 ("\xe2\x88\x92")) + " dB"; },
                60.0f / 66.0f));
            knobs.add (new Knob ("label.filter",
                [this] { return (pad().filter + 1.0f) * 0.5f; },
                [this] (float v) { auto p = pad(); p.filter = v * 2.0f - 1.0f; if (std::abs (p.filter) < 0.03f) p.filter = 0.0f; set (p); },
                [this] { bool lp, on; const float hz = filterCutoff (pad().filter, lp, on);
                         if (! on) return tr ("label.off");
                         return String (lp ? "LP " : "HP ") + (hz >= 1000.0f ? localNumber (hz / 1000.0f, 1) + "k" : String ((int) hz)); },
                0.5f));
            knobs.add (new Knob ("label.attack",
                [this] { return std::sqrt (pad().attackMs / 2000.0f); },
                [this] (float v) { auto p = pad(); p.attackMs = v * v * 2000.0f; set (p); },
                [this] { return msText (pad().attackMs); }, std::sqrt (1.0f / 2000.0f)));
            knobs.add (new Knob ("label.release",
                [this] { return std::sqrt ((pad().releaseMs - 1.0f) / 4999.0f); },
                [this] (float v) { auto p = pad(); p.releaseMs = 1.0f + v * v * 4999.0f; set (p); },
                [this] { return msText (pad().releaseMs); }, std::sqrt (39.0f / 4999.0f)));
            for (auto* k : knobs) addAndMakeVisible (k);

            pitch = std::make_unique<Stepper> ("label.padPitch",
                [this] (int d) { auto p = pad(); p.pitch = jlimit (-24, 24, p.pitch + d); set (p); },
                [this] { return signedInt (pad().pitch) + " st"; });
            tempo = std::make_unique<Stepper> ("label.padTempo",
                [this] (int d) { auto p = pad(); p.tempo = jlimit (-50.0f, 100.0f, std::round (p.tempo) + d); set (p); },
                [this] { return signedInt ((int) std::round (pad().tempo)) + " %"; });
            addAndMakeVisible (*pitch);
            addAndMakeVisible (*tempo);

            reverse.setTooltipKey ("tip.reverse");
            reverse.onClick = [this] { auto p = pad(); p.reverse = ! p.reverse; set (p); };
            keep.setTooltipKey ("tip.keepTempo");
            keep.onClick = [this] { auto p = pad(); p.keepTempo = ! p.keepTempo; set (p); };
            for (auto* c2 : { &reverse, &keep }) { c2->radius = 8.0f; addAndMakeVisible (c2); }
        }

        static String msText (float ms) { return ms >= 1000.0f ? localNumber (ms / 1000.0f, 2) + " s" : String ((int) std::round (ms)) + " ms"; }

        const PadSettings& pad() const { return proc.getPad (proc.getSelectedPad()); }
        void set (const PadSettings& p) { proc.setPad (proc.getSelectedPad(), p); owner.refresh(); }

        void refresh()
        {
            reverse.setOn (pad().reverse);
            keep.setOn (pad().keepTempo);
            const bool any = proc.hasFile();
            for (auto* comp : getChildren()) comp->setEnabled (any);
            repaint();
        }

        void paint (Graphics& g) override
        {
            const auto& c = colours();
            const auto r = getLocalBounds().toFloat();
            g.setColour (c.panel);
            g.fillRoundedRectangle (r.reduced (0.5f), 10.0f);
            g.setColour (c.line);
            g.drawRoundedRectangle (r.reduced (0.5f), 10.0f, 1.0f);
            const int sel = proc.getSelectedPad();
            g.setFont (uiFont (11.0f, ds::Weight::bold));
            g.setColour (c.muted);
            // nur Anzeige: Name, Farbe und Note stellt man per Rechtsklick auf das Pad ein
            g.drawText (tr ("label.padNote", sel + 1, noteName (proc.padNote (sel))), 16, 15, 186, 14, Justification::centredLeft, false);
            g.setColour (padColours[pad().colour]);
            g.fillRoundedRectangle (16.0f, 36.0f, 5.0f, 30.0f, 2.5f);
            g.setColour (c.text);
            g.setFont (uiFont (17.0f, ds::Weight::bold));
            g.drawText (proc.hasFile() ? proc.padDisplayName (sel) : String ("-"), 28, 34, 174, 34, Justification::centredLeft, true);
            g.setFont (uiFont (11.0f, ds::Weight::regular));
            g.setColour (c.muted);
            g.drawFittedText (tr ("label.rightClickHint"), 16, 72, 186, 26, Justification::topLeft, 2);
            g.setColour (c.line);
            g.fillRect (knobs.getLast()->getRight() + 10, 20, 1, 64);
        }


        void resized() override
        {
            int x = 16 + 186 + 6;
            for (auto* k : knobs) { k->setBounds (x, 12, 84, 82); x += 84 + 6; }
            x += 22;
            pitch->setBounds (x, 22, 122, 58); x += 122 + 10;
            tempo->setBounds (x, 22, 122, 58);
            const int kw = (int) keep.preferredWidth (36), rw = (int) reverse.preferredWidth (36);
            keep.setBounds (getWidth() - 16 - kw, 34, kw, 36);
            reverse.setBounds (keep.getX() - 6 - rw, 34, rw, 36);
        }

        Content& owner;
        SamplerProcessor& proc;
        OwnedArray<Knob> knobs;
        std::unique_ptr<Stepper> pitch, tempo;
        Chip reverse, keep;
    };

    //==============================================================================
    // Werkzeuge: automatisch schneiden, 16/32, Pad als WAV ziehen
    class Content::Toolbar : public Component
    {
    public:
        /** Knopf, aus dem man das gewählte Pad als WAV-Datei herausziehen kann. */
        class DragOut : public Chip
        {
        public:
            DragOut (SamplerProcessor& p) : Chip (Style::accent, [] { return tr ("label.dragWav"); }, icons::download), proc (p)
            {
                fontPx = 13.0f; weight = ds::Weight::bold; radius = 8.0f;
                setTooltipKey ("tip.dragWav");
            }
            void mouseDrag (const MouseEvent& e) override
            {
                if (started || e.getDistanceFromDragStart() < 6) return;
                started = true;
                const int pad = proc.getSelectedPad();
                auto r = proc.getRendered (pad);
                if (r == nullptr || r->audio.getNumSamples() == 0) return;
                auto dir = File::getSpecialLocation (File::tempDirectory).getChildFile ("FH Sampler");
                dir.createDirectory();
                auto name = File::createLegalFileName (proc.padDisplayName (pad)).replaceCharacter ('.', '-');
                auto file = dir.getChildFile ("Pad " + String (pad + 1) + " " + name + ".wav");
                file.deleteFile();
                if (std::unique_ptr<OutputStream> out { file.createOutputStream() }; out != nullptr)
                {
                    WavAudioFormat wav;
                    auto writer = wav.createWriterFor (out, AudioFormatWriterOptions().withSampleRate (r->sampleRate).withNumChannels (2).withBitsPerSample (24));
                    if (writer != nullptr)
                        writer->writeFromAudioSampleBuffer (r->audio, 0, r->audio.getNumSamples());
                }
                DragAndDropContainer::performExternalDragDropOfFiles ({ file.getFullPathName() }, false, this);
            }
            void mouseUp (const MouseEvent& e) override { started = false; Chip::mouseUp (e); }
            SamplerProcessor& proc;
            bool started = false;
        };

        explicit Toolbar (Content& c) : owner (c), proc (c.proc),
            keyboard (Chip::Style::outline, [] { return tr ("label.keyboard"); }),
            a (Chip::Style::segment, [] { return String ("A"); }),
            b (Chip::Style::segment, [] { return String ("B"); }),
            dragOut (c.proc)
        {
            addAndMakeVisible (modes);
            const char* keys[] { "label.modeTransients", "label.modeGrid", "label.modeFinds", "label.modeRandom" };
            for (int i = 0; i < 4; ++i)
            {
                const String k = keys[i];
                auto* m = modeChips.add (new Chip (Chip::Style::segment, [k] { return tr (k); }));
                m->setTooltipKey (String (keys[i]).replace ("label.", "tip."));
                m->onClick = [this, i] { proc.autoSlice ((SliceMode) i); owner.refresh(); };
                modes.addAndMakeVisible (m);
            }
            addAndMakeVisible (banks);
            for (int i = 0; i < 2; ++i)
            {
                auto* bk = bankChips.add (new Chip (Chip::Style::segment, [i] { return String (i == 0 ? "16" : "32"); }));
                bk->weight = ds::Weight::bold; bk->padX = 10.0f;
                bk->setTooltipKey ("tip.bank");
                bk->onClick = [this, i] { setBank (i == 1); };
                banks.addAndMakeVisible (bk);
            }
            keyboard.radius = 8.0f; keyboard.setEnabled (false); keyboard.setTooltipKey ("tip.later");
            addAndMakeVisible (keyboard);
            addAndMakeVisible (ab);
            a.setOn (true);
            for (auto* x : { &a, &b }) { x->setEnabled (false); x->setTooltipKey ("tip.later"); x->minW = 30.0f; ab.addAndMakeVisible (x); }
            addAndMakeVisible (dragOut);
        }

        void setBank (bool thirtyTwo)
        {
            if (auto* p = proc.params.getParameter ("pads"))
            {
                p->beginChangeGesture();
                p->setValueNotifyingHost (thirtyTwo ? 1.0f : 0.0f);
                p->endChangeGesture();
            }
            // Pads 17-32 noch leer: für alle 32 neu schneiden (Bearbeitungen bleiben sonst erhalten)
            if (thirtyTwo && proc.hasFile())
            {
                bool empty = true;
                for (int i = 16; i < 32; ++i) if (proc.getPad (i).length() > 0) empty = false;
                if (empty) proc.autoSlice (proc.getSliceMode());
            }
            if (! thirtyTwo && proc.getSelectedPad() >= 16) proc.setSelectedPad (0);
            owner.refresh();
            owner.resized();
        }

        void refresh()
        {
            for (int i = 0; i < 4; ++i) { modeChips[i]->setOn ((int) proc.getSliceMode() == i); modeChips[i]->setEnabled (proc.hasFile()); }
            bankChips[0]->setOn (proc.numPads() == 16);
            bankChips[1]->setOn (proc.numPads() == 32);
            dragOut.setEnabled (proc.hasFile());
            repaint();
        }

        void paint (Graphics& g) override
        {
            g.setFont (uiFont (13.0f, ds::Weight::regular));
            g.setColour (colours().muted);
            g.drawText (tr ("label.autoSlice"), modes.getRight() + 10, 0, 220, getHeight(), Justification::centredLeft, false);
        }

        void resized() override
        {
            const int h = getHeight();
            int x = 3;
            for (auto* m : modeChips) { const int w = (int) m->preferredWidth (28); m->setBounds (x, 3, w, h - 6); x += w; }
            modes.setBounds (0, 0, x + 3, h);
            int right = getWidth();
            const int dw = (int) dragOut.preferredWidth (h);
            dragOut.setBounds (right - dw, 0, dw, h); right -= dw + 8;
            ab.setBounds (right - 66, 0, 66, h); right -= 66 + 8;
            a.setBounds (3, 3, 30, h - 6); b.setBounds (33, 3, 30, h - 6);
            const int kw = (int) keyboard.preferredWidth (h);
            keyboard.setBounds (right - kw, 0, kw, h); right -= kw + 8;
            banks.setBounds (right - 82, 0, 82, h);
            bankChips[0]->setBounds (3, 3, 38, h - 6); bankChips[1]->setBounds (41, 3, 38, h - 6);
        }

        Content& owner;
        SamplerProcessor& proc;
        Group modes, banks, ab;
        OwnedArray<Chip> modeChips, bankChips;
        Chip keyboard, a, b;
        DragOut dragOut;
    };

    //==============================================================================
    // Pads
    class Content::PadGrid : public Component
    {
    public:
        explicit PadGrid (Content& c) : owner (c), proc (c.proc) { noFocus (*this); }

        static constexpr float ringRoom = 5.0f;   // Platz für den Auswahl-Ring am Rand (sonst abgeschnitten)

        Rectangle<float> padRect (int i) const
        {
            const auto area = getLocalBounds().toFloat().reduced (ringRoom);
            const int n = proc.numPads(), rows = n / 8;
            const float gap = n == 32 ? 6.0f : 8.0f;
            const float w = (area.getWidth() - gap * 7.0f) / 8.0f, h = (area.getHeight() - gap * (rows - 1)) / rows;
            return { area.getX() + (i % 8) * (w + gap), area.getY() + (i / 8) * (h + gap), w, h };
        }

        void paint (Graphics& g) override
        {
            const auto& c = colours();
            const int n = proc.numPads();
            const bool big = n == 32;
            const auto mask = proc.getPlayingMask();
            const int sel = proc.getSelectedPad();
            for (int i = 0; i < n; ++i)
            {
                const auto r = padRect (i);
                const auto& p = proc.getPad (i);
                const bool has = p.length() > 0;
                auto col = padColours[p.colour];
                if (! has) col = c.well;
                else if (i != sel) col = col.withAlpha (0.8f);
                if (i == sel)
                {
                    g.setColour (c.text);
                    g.fillRoundedRectangle (r.expanded (4.0f), 11.0f);
                    g.setColour (c.bg);
                    g.fillRoundedRectangle (r.expanded (2.0f), 9.5f);
                }
                g.setColour (col);
                g.fillRoundedRectangle (r, 8.0f);
                if (pressed == i) { g.setColour (Colours::white.withAlpha (0.18f)); g.fillRoundedRectangle (r, 8.0f); }

                const auto inner = r.reduced (big ? 8.0f : 10.0f, big ? 6.0f : 9.0f);
                const auto ink = has ? padInk : c.muted;
                g.setColour (ink);
                g.setFont (uiFont (big ? 14.0f : 18.0f, ds::Weight::bold));
                g.drawText (String (i + 1), inner.withHeight (big ? 16.0f : 20.0f), Justification::topLeft, false);
                if ((mask >> i) & 1u)
                {
                    const auto bf = uiFont (big ? 10.0f : 11.0f, ds::Weight::bold);
                    const auto label = tr ("label.playing");
                    const float bw = textWidth (bf, label) + 23.0f, bh = big ? 16.0f : 18.0f;
                    const auto badge = Rectangle<float> (inner.getRight() - bw, inner.getY(), bw, bh);
                    g.setColour (padInk);
                    g.fillRoundedRectangle (badge, bh * 0.5f);
                    Path tri; tri.addTriangle (badge.getX() + 7.0f, badge.getCentreY() - 4.0f, badge.getX() + 7.0f, badge.getCentreY() + 4.0f, badge.getX() + 14.0f, badge.getCentreY());
                    g.setColour (Colours::white);
                    g.fillPath (tri);
                    g.setFont (bf);
                    g.drawText (label, badge.withTrimmedLeft (17.0f), Justification::centredLeft, false);
                }
                const auto nf = uiFont (big ? 10.0f : 11.0f);
                const auto note = noteName (proc.padNote (i));
                const float nw = textWidth (nf, note) + 2.0f;
                const auto bottom = inner.withTop (inner.getBottom() - 16.0f);
                g.setFont (nf);
                g.setColour (ink.withAlpha (0.7f));
                g.drawText (note, bottom.withLeft (bottom.getRight() - nw), Justification::bottomRight, false);
                g.setFont (uiFont (big ? 12.0f : 13.0f));
                g.setColour (ink);
                g.drawText (has ? proc.padDisplayName (i) : String ("-"), bottom.withTrimmedRight (nw + 4.0f), Justification::bottomLeft, true);
            }

            // Ziehen: Ziel markieren, gezogenes Pad halb durchsichtig an der Maus
            if (dragging && pressed >= 0)
            {
                if (dropTarget >= 0 && dropTarget != pressed)
                {
                    g.setColour (c.accent);
                    g.drawRoundedRectangle (padRect (dropTarget).expanded (2.5f), 10.0f, 3.0f);
                }
                const auto src = padRect (pressed);
                const auto ghost = src.withCentre (dragPos);
                g.setColour (padColours[proc.getPad (pressed).colour].withAlpha (0.55f));
                g.fillRoundedRectangle (ghost, 8.0f);
                g.setColour (padInk);
                g.setFont (uiFont (14.0f, ds::Weight::bold));
                g.drawText (String (pressed + 1) + "  " + proc.padDisplayName (pressed), ghost.reduced (10.0f, 6.0f), Justification::topLeft, true);
            }
        }

        int padAt (Point<float> p) const
        {
            for (int i = 0; i < proc.numPads(); ++i)
                if (padRect (i).contains (p)) return i;
            return -1;
        }
        void mouseDown (const MouseEvent& e) override
        {
            dragging = false;
            const int hit = padAt (e.position);
            if (hit < 0) return;
            if (e.mods.isPopupMenu())   // Rechtsklick: Name, Farbe, Note
            {
                proc.setSelectedPad (hit);
                owner.refresh();
                owner.openPadMenu (hit, padRect (hit));
                return;
            }
            pressed = hit;
            proc.setSelectedPad (pressed);
            proc.triggerPad (pressed, true);
            owner.refresh();
        }
        void mouseDrag (const MouseEvent& e) override
        {
            if (pressed < 0) return;
            if (! dragging && e.getDistanceFromDragStart() > 6 && proc.getPad (pressed).length() > 0)
            {
                dragging = true;
                proc.triggerPad (pressed, false);   // beim Ziehen nicht weiterspielen
            }
            if (dragging)
            {
                dragPos = e.position;
                dropTarget = padAt (e.position);
                repaint();
            }
        }
        void mouseUp (const MouseEvent& e) override
        {
            if (pressed >= 0)
            {
                if (dragging)
                {
                    const int target = padAt (e.position);
                    if (target >= 0 && target != pressed)
                        proc.swapPads (pressed, target);   // tauschen; leeres Ziel = verschieben
                    owner.refresh();
                }
                else
                    proc.triggerPad (pressed, false);
            }
            pressed = -1;
            dragging = false;
            dropTarget = -1;
            repaint();
        }

        Content& owner;
        SamplerProcessor& proc;
        int pressed = -1, dropTarget = -1;
        bool dragging = false;
        Point<float> dragPos;
    };

    //==============================================================================
    // Analyse anpassen
    class Content::Dialog : public Component
    {
    public:
        explicit Dialog (Content& c) : owner (c), proc (c.proc),
            close (Chip::Style::plain, nullptr, icons::close),
            half (Chip::Style::outline, [] { return String (CharPointer_UTF8 ("\xc2\xbd")); }),
            twice (Chip::Style::outline, [] { return String (CharPointer_UTF8 ("\xc3\x97" "2")); }),
            reanalyse (Chip::Style::outline, [] { return tr ("label.reanalyse"); }),
            apply (Chip::Style::accent, [] { return tr ("label.apply"); }),
            minor (Chip::Style::segment, [] { return tr ("label.minor"); }),
            major (Chip::Style::segment, [] { return tr ("label.major"); })
        {
            close.iconPx = 14.0f; close.minW = 28.0f; close.setTooltipKey ("tip.close");
            close.onClick = [this] { setVisible (false); };
            addAndMakeVisible (close);

            for (int i = 0; i < 5; ++i)
            {
                auto* row = bpmRows.add (new Chip (Chip::Style::toggle, nullptr));
                row->onClick = [this, i] { pickBpm (i); };
                addAndMakeVisible (row);
            }
            own.setFont (uiFont (14.0f));
            own.setInputRestrictions (6, "0123456789.,");
            own.onTextChange = [this] { if (own.hasKeyboardFocus (false)) { choice = 5; customBpm = parse (own.getText()); refreshRows(); } };
            own.onReturnKey = [this] { unfocusAllComponents(); };
            addAndMakeVisible (own);
            half.onClick = [this] { setCustom (currentBpm() / 2.0); };
            twice.onClick = [this] { setCustom (currentBpm() * 2.0); };
            for (auto* x : { &half, &twice }) { x->weight = ds::Weight::bold; x->fontPx = 12.0f; x->radius = 7.0f; addAndMakeVisible (x); }

            for (int i = 0; i < 3; ++i)
            {
                auto* row = keyRows.add (new Chip (Chip::Style::toggle, nullptr));
                row->onClick = [this, i] { if (i < (int) keyOpts.size()) { key = keyOpts[(size_t) i].key; refreshRows(); } };
                addAndMakeVisible (row);
            }
            static const char* names[] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
            for (int r = 0; r < 12; ++r)
            {
                const String nm = names[r];
                auto* rc = roots.add (new Chip (Chip::Style::accent, [nm] { return nm; }));
                rc->accentOnlyWhenOn = true; rc->fontPx = 12.0f; rc->weight = ds::Weight::bold; rc->minW = 10.0f;
                rc->onClick = [this, r] { key = keyfind::makeKey (r, key < 0 || keyfind::isMinor (key)); refreshRows(); };
                addAndMakeVisible (rc);
            }
            addAndMakeVisible (modeGroup);
            for (auto* m : { &minor, &major }) { m->fontPx = 12.0f; m->weight = ds::Weight::bold; modeGroup.addAndMakeVisible (m); }
            minor.onClick = [this] { key = keyfind::makeKey (key < 0 ? 9 : keyfind::tonicOf (key), true); refreshRows(); };
            major.onClick = [this] { key = keyfind::makeKey (key < 0 ? 0 : keyfind::tonicOf (key), false); refreshRows(); };

            reanalyse.radius = 7.0f; reanalyse.setTooltipKey ("tip.reanalyse");
            reanalyse.onClick = [this] { open(); };
            apply.radius = 7.0f; apply.weight = ds::Weight::bold;
            apply.onClick = [this]
            {
                const double bpm = currentBpm();
                if (bpm >= 20.0 && bpm <= 400.0 && std::abs (bpm - proc.getGrid().bpm) > 1.0e-6) proc.setOriginalBpm (bpm);
                if (key != proc.getFileKey()) proc.setFileKey (key);
                setVisible (false);
                owner.refresh();
            };
            addAndMakeVisible (reanalyse);
            addAndMakeVisible (apply);
        }

        static double parse (const String& s) { return s.replaceCharacter (',', '.').getDoubleValue(); }

        /** Öffnen: erkannte Werte als Ausgang, aktuelle Wahl markiert. */
        void open()
        {
            const auto* an = proc.getAnalysis();
            if (an == nullptr) return;
            detected = an->bpm;
            for (auto& f : found) f = 0.0;
            keyOpts = an->keyOptions;
            const double cur = proc.getGrid().bpm;
            choice = std::abs (cur - detected) < 1.0e-6 ? 0 : 5;
            customBpm = cur;
            own.setText (localNumber (cur, 1), false);
            key = proc.getFileKey();
            refreshRows();
            setVisible (true);
            toFront (false);
        }

        double currentBpm() const
        {
            if (choice == 0) return detected;
            if (choice >= 1 && choice <= 4) return found[(size_t) choice - 1];
            return customBpm;
        }

        void pickBpm (int i)
        {
            static const double ranges[4][2] { { 50, 100 }, { 75, 150 }, { 100, 200 }, { 150, 300 } };
            if (i >= 1)
                found[(size_t) i - 1] = proc.findTempoInRange (ranges[i - 1][0], ranges[i - 1][1]);   // neu suchen
            choice = i;
            own.setText (localNumber (currentBpm(), 1), false);
            refreshRows();
        }

        void setCustom (double v)
        {
            customBpm = jlimit (20.0, 400.0, v);
            choice = 5;
            own.setText (localNumber (customBpm, 1), false);
            refreshRows();
        }

        void refreshRows()
        {
            static const char* rangeKeys[] { "label.range50", "label.range75", "label.range100", "label.range150" };
            for (int i = 0; i < 5; ++i)
            {
                auto* r = bpmRows[i];
                String l, hint;
                if (i == 0) { l = localNumber (detected, 1); hint = tr ("label.detected"); }
                else        { l = tr (rangeKeys[i - 1]); hint = found[(size_t) i - 1] > 0.0 ? localNumber (found[(size_t) i - 1], 1) + " BPM" : tr ("label.searchAgain"); }
                r->text = [l] { return l; };
                r->tipKey = {};
                r->setOn (choice == i);
                rowHints.set (i, hint);
            }
            for (int i = 0; i < 3; ++i)
            {
                auto* r = keyRows[i];
                if (i < (int) keyOpts.size())
                {
                    const auto& o = keyOpts[(size_t) i];
                    const auto pct = String (roundToInt (o.probability * 100.0f)) + " %";
                    const String nm = keyName (o.key);
                    r->text = [nm] { return nm; };
                    keyHints.set (i, o.role == 0 ? tr ("label.detectedPct", pct) : o.role == 1 ? tr ("label.relativePct", pct) : pct);
                    r->setOn (key == o.key);
                    r->setVisible (true);
                }
                else r->setVisible (false);
            }
            for (int i = 0; i < 12; ++i) roots[i]->setOn (key >= 0 && keyfind::tonicOf (key) == i);
            minor.setOn (key < 0 || keyfind::isMinor (key));
            major.setOn (key >= 0 && ! keyfind::isMinor (key));
            const auto& c = colours();
            own.setColour (TextEditor::backgroundColourId, c.well);
            own.setColour (TextEditor::textColourId, c.text);
            own.setColour (TextEditor::outlineColourId, choice == 5 ? c.accent : Colours::transparentBlack);
            own.setColour (TextEditor::focusedOutlineColourId, c.accent);
            own.setColour (CaretComponent::caretColourId, c.text);
            own.applyColourToAllText (c.text);
            repaint();
        }

        void paint (Graphics& g) override
        {
            const auto& c = colours();
            const auto r = getLocalBounds().toFloat().reduced (10.0f);
            for (int i = 0; i < 4; ++i)
            {
                g.setColour (Colours::black.withAlpha (0.08f));
                g.fillRoundedRectangle (r.expanded ((float) (i * 2)).translated (0, 8), 12.0f + i * 2);
            }
            g.setColour (c.panel);
            g.fillRoundedRectangle (r, 12.0f);
            g.setColour (c.line);
            g.drawRoundedRectangle (r.reduced (0.5f), 12.0f, 1.0f);
            g.setColour (c.text);
            g.setFont (uiFont (15.0f, ds::Weight::bold));
            g.drawText (tr ("label.adjustAnalysis"), 26, 26, 300, 28, Justification::centredLeft, false);
            auto caption = [&] (const String& key, int x, int y)
            {
                g.setFont (uiFont (11.0f, ds::Weight::bold));
                g.setColour (c.muted);
                g.drawText (tr (key).toUpperCase(), x, y, 240, 14, Justification::centredLeft, false);
            };
            caption ("label.tempoBpm", 26, 68);
            caption ("label.ownBpm", 26, own.getY() - 20);
            caption ("label.keyTitle", 279, 68);
            caption ("label.chooseKey", 279, roots[0]->getY() - 20);
            g.setFont (uiFont (11.0f, ds::Weight::regular));
            g.setColour (c.muted);
            for (int i = 0; i < 5; ++i)
                g.drawText (rowHints[i], bpmRows[i]->getBounds().reduced (12, 0), Justification::centredRight, false);
            for (int i = 0; i < 3; ++i)
                if (keyRows[i]->isVisible())
                    g.drawText (keyHints[i], keyRows[i]->getBounds().reduced (12, 0), Justification::centredRight, false);
            g.setColour (c.line);
            g.fillRect (26, apply.getY() - 12, getWidth() - 52, 1);
        }

        void resized() override
        {
            const int x0 = 26, colW = 235, x1 = 279;
            close.setBounds (getWidth() - 26 - 28, 26, 28, 28);
            int y = 88;
            for (auto* r : bpmRows) { r->setBounds (x0, y, colW, 32); r->style = Chip::Style::toggle; y += 38; }
            for (auto* r : bpmRows) { r->padX = 12.0f; }
            own.setBounds (x0, y + 22, colW - 92, 32);
            half.setBounds (x0 + colW - 86, y + 22, 40, 32);
            twice.setBounds (x0 + colW - 40, y + 22, 40, 32);
            y = 88;
            for (auto* r : keyRows) { r->setBounds (x1, y, colW, 32); y += 38; }
            y += 22;
            for (int i = 0; i < 12; ++i)
                roots[i]->setBounds (x1 + (i % 6) * 40, y + (i / 6) * 32, 36, 28);
            y += 64;
            modeGroup.setBounds (x1, y, colW, 32);
            minor.setBounds (3, 3, (colW - 6) / 2, 26); major.setBounds (3 + (colW - 6) / 2, 3, (colW - 6) / 2, 26);
            const int by = getHeight() - 26 - 32;
            reanalyse.setBounds (x0, by, (int) reanalyse.preferredWidth (32), 32);
            const int aw = (int) apply.preferredWidth (32) + 8;
            apply.setBounds (getWidth() - 26 - aw, by, aw, 32);
        }

        Content& owner;
        SamplerProcessor& proc;
        Chip close, half, twice, reanalyse, apply, minor, major;
        OwnedArray<Chip> bpmRows, keyRows, roots;
        Group modeGroup;
        TextEditor own;
        StringArray rowHints { "", "", "", "", "" }, keyHints { "", "", "" };
        double detected = 120.0, customBpm = 120.0;
        std::array<double, 4> found {};
        int choice = 0, key = -1;
        std::vector<KeyOption> keyOpts;
    };

    //==============================================================================
    /** Rechtsklick auf ein Pad: Name, Farbe und MIDI-Note (Doppelbelegung: das andere Pad bekommt die bisherige Note). */
    class PadPopup : public Component
    {
    public:
        PadPopup (SamplerProcessor& p, int padIndex, std::function<void()> changedFn)
            : proc (p), pad (padIndex), onChange (std::move (changedFn)),
              down (Chip::Style::plain, nullptr, icons::down),
              up (Chip::Style::plain, nullptr, icons::up),
              reset (Chip::Style::outline, [] { return tr ("label.defaultNote"); })
        {
            const auto& c = colours();
            name.setFont (uiFont (15.0f, ds::Weight::bold));
            name.setText (proc.getPad (pad).name, false);
            name.setTextToShowWhenEmpty (proc.padDisplayName (pad), c.muted);
            name.setColour (TextEditor::backgroundColourId, c.well);
            name.setColour (TextEditor::textColourId, c.text);
            name.setColour (TextEditor::outlineColourId, Colours::transparentBlack);
            name.setColour (TextEditor::focusedOutlineColourId, c.accent);
            name.setColour (CaretComponent::caretColourId, c.text);
            name.onTextChange = [this] { auto s = proc.getPad (pad); s.name = name.getText().trim(); proc.setPad (pad, s); changed(); };
            name.onReturnKey = [this] { if (auto* box = findParentComponentOfClass<CallOutBox>()) box->dismiss(); };
            addAndMakeVisible (name);
            down.setTooltipKey ("tip.noteDown"); down.onClick = [this] { stepNote (-1); };
            up.setTooltipKey ("tip.noteUp");     up.onClick = [this] { stepNote (+1); };
            reset.radius = 7.0f; reset.fontPx = 12.0f; reset.setTooltipKey ("tip.defaultNote");
            reset.onClick = [this] { proc.setPadNote (pad, -1); changed(); };
            for (auto* x : { &down, &up, &reset }) addAndMakeVisible (x);
            setSize (284, 176);
        }

        void stepNote (int d) { proc.setPadNote (pad, jlimit (0, 127, proc.padNote (pad) + d)); changed(); }
        void changed() { repaint(); if (onChange) onChange(); }

        Rectangle<float> swatch (int i) const { return { 14.0f + i * 32.0f, 82.0f, 24.0f, 24.0f }; }

        void paint (Graphics& g) override
        {
            const auto& c = colours();
            g.fillAll (c.panel);
            g.setFont (uiFont (11.0f, ds::Weight::bold));
            g.setColour (c.muted);
            g.drawText (tr ("label.padTitle", pad + 1), 14, 8, 200, 16, Justification::centredLeft, false);
            for (int i = 0; i < numColours; ++i)
            {
                const auto sw = swatch (i);
                g.setColour (padColours[i]);
                g.fillEllipse (sw.reduced (3.0f));
                if (i == proc.getPad (pad).colour) { g.setColour (c.text); g.drawEllipse (sw.reduced (1.0f), 2.0f); }
            }
            g.setFont (uiFont (11.0f, ds::Weight::bold));
            g.setColour (c.muted);
            g.drawText (tr ("label.midiNote"), 14, 124, 80, 16, Justification::centredLeft, false);
            const int n = proc.padNote (pad);
            g.setColour (c.text);
            g.setFont (uiFont (15.0f, ds::Weight::bold));
            g.drawText (noteName (n) + "  (" + String (n) + ")", 44, 140, 92, 28, Justification::centred, false);
        }

        void mouseDown (const MouseEvent& e) override
        {
            for (int i = 0; i < numColours; ++i)
                if (swatch (i).contains (e.position)) { auto s = proc.getPad (pad); s.colour = i; proc.setPad (pad, s); changed(); }
        }
        void mouseWheelMove (const MouseEvent& e, const MouseWheelDetails& w) override
        {
            if (e.position.y > 120.0f) stepNote (w.deltaY > 0 ? 1 : -1);
        }

        void resized() override
        {
            name.setBounds (14, 28, getWidth() - 28, 34);
            down.setBounds (14, 140, 28, 28);
            up.setBounds (138, 140, 28, 28);
            reset.setBounds (176, 140, getWidth() - 190, 28);
        }

        SamplerProcessor& proc;
        int pad;
        std::function<void()> onChange;
        TextEditor name;
        Chip down, up, reset;
    };

    void Content::openPadMenu (int pad, Rectangle<float> padArea)
    {
        auto popup = std::make_unique<PadPopup> (proc, pad, [this] { refresh(); });
        CallOutBox::launchAsynchronously (std::move (popup), padGrid->localAreaToGlobal (padArea.toNearestInt()), nullptr);
    }

    //==============================================================================
    Content::Content (SamplerProcessor& p) : proc (p)
    {
        header = std::make_unique<Header> (*this);
        overview = std::make_unique<Overview> (*this);
        wave = std::make_unique<Wave> (*this);
        strip = std::make_unique<Strip> (*this);
        toolbar = std::make_unique<Toolbar> (*this);
        padGrid = std::make_unique<PadGrid> (*this);
        dialog = std::make_unique<Dialog> (*this);
        for (Component* c : { (Component*) header.get(), (Component*) overview.get(), (Component*) wave.get(),
                              (Component*) strip.get(), (Component*) toolbar.get(), (Component*) padGrid.get() })
            addAndMakeVisible (c);
        addChildComponent (*dialog);
        setSize (logicalW, logicalH);
        fitView();
        refresh();
    }

    Content::~Content() = default;

    void Content::resized()
    {
        big = proc.numPads() == 32;
        header->setBounds (0, 0, logicalW, 56);
        overview->setBounds (18, 68, logicalW - 36, 30);
        const int waveH = big ? 220 : 276;
        wave->setBounds (18, 108, logicalW - 36, waveH);
        strip->setBounds (18, wave->getBottom() + 12, logicalW - 36, 104);
        const int tbTop = strip->getBottom() + (big ? 10 : 12);
        toolbar->setBounds (18, tbTop, logicalW - 36, 34);
        const int padTop = toolbar->getBottom() + 8;
        padGrid->setBounds (17, padTop - 1, logicalW - 34, logicalH - (big ? 12 : 16) - padTop + 6);
        dialog->setBounds (140, 50, 540, 470);
    }

    void Content::fitView()
    {
        view.start = 0.0;
        view.end = fileLength();
    }

    void Content::clampView()
    {
        const double len = fileLength();
        double span = jlimit (256.0, jmax (256.0, len), view.span());
        if (view.start < 0.0) view.start = 0.0;
        if (view.start + span > len) view.start = jmax (0.0, len - span);
        view.end = view.start + span;
    }

    void Content::openFileChooser()
    {
        chooser = std::make_unique<FileChooser> (tr ("label.chooseFile"), File(), "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles, [this] (const FileChooser& fc)
        {
            const auto f = fc.getResult();
            if (f.existsAsFile())
                proc.loadFile (f);
            refresh();
        });
    }

    void Content::toggleDialog()
    {
        if (dialog->isVisible()) dialog->setVisible (false);
        else dialog->open();
    }

    void Content::refresh()
    {
        auto src = proc.getSource();
        if (src.get() != lastSource)
        {
            lastSource = src.get();
            fitView();
            dialog->setVisible (false);
        }
        if (big != (proc.numPads() == 32))
            resized();
        header->refresh();
        header->resized();
        strip->refresh();
        toolbar->refresh();
        repaint();
    }

    void Content::tick()
    {
        const int v = proc.getModelVersion();
        if (v != lastVersion)
        {
            lastVersion = v;
            refresh();
        }
        else
        {
            int pad = -1;
            const bool playing = proc.getPlayPosition (pad) >= 0.0 || proc.getPlayingMask() != 0;
            if (playing || wasPlaying)
            {
                wave->repaint();
                padGrid->repaint();
                header->refresh();
            }
            wasPlaying = playing;
            if (proc.hasFile() && (! proc.stemsReady() || proc.stemPhase() != 0))
                header->repaint();
            if (proc.stemsReady() != stemsShown)
            {
                stemsShown = proc.stemsReady();
                header->refresh();
            }
            header->repaint (header->tempoValueArea.toNearestInt().expanded (4));
        }
    }

    //==============================================================================
    SamplerEditor::SamplerEditor (SamplerProcessor& p) : AudioProcessorEditor (p), processor (p)
    {
        content = std::make_unique<Content> (p);
        addAndMakeVisible (*content);
        setResizable (true, true);
        if (auto* c = getConstrainer())
        {
            c->setFixedAspectRatio ((double) logicalW / logicalH);
            c->setSizeLimits ((int) (logicalW * 0.6), (int) (logicalH * 0.6), logicalW * 2, logicalH * 2);
        }
        setSize (logicalW, logicalH);
        ds::Theme::get().addChangeListener (this);
        startTimerHz (30);
    }

    SamplerEditor::~SamplerEditor()
    {
        ds::Theme::get().removeChangeListener (this);
        stopTimer();
    }

    void SamplerEditor::paint (Graphics& g) { g.fillAll (colours().bg); }

    void SamplerEditor::resized()
    {
        const float f = (float) getWidth() / (float) logicalW;
        content->setTransform (AffineTransform::scale (f));
        content->setBounds (0, 0, logicalW, logicalH);
    }

    void SamplerEditor::timerCallback() { content->tick(); }
    void SamplerEditor::changeListenerCallback (ChangeBroadcaster*) { content->refresh(); repaint(); }

    bool SamplerEditor::isInterestedInFileDrag (const StringArray& files)
    {
        for (auto& f : files)
            if (File (f).hasFileExtension ("wav;aif;aiff;flac;ogg;mp3"))
                return true;
        return false;
    }

    void SamplerEditor::filesDropped (const StringArray& files, int, int)
    {
        for (auto& f : files)
            if (File (f).hasFileExtension ("wav;aif;aiff;flac;ogg;mp3"))
            {
                processor.loadFile (File (f));
                content->refresh();
                return;
            }
    }

    Component& SamplerEditor::getWaveComponent()              { return *content->wave; }
    float SamplerEditor::waveXForSample (double s) const       { return content->wave->xFor (s); }
    Array<double> SamplerEditor::visibleBarStarts() const      { return content->wave->visibleBars(); }
    Component& SamplerEditor::getPadGridComponent()            { return *content->padGrid; }
    Point<float> SamplerEditor::padCentre (int pad) const      { return content->padGrid->padRect (pad).getCentre(); }
    void SamplerEditor::showWholeFile()                        { content->refresh(); content->fitView(); content->repaint(); }

    //==============================================================================
    AudioProcessorEditor* SamplerProcessor::createEditor()
    {
        return new SamplerEditor (*this);
    }
}

AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new fhs::SamplerProcessor();
}
