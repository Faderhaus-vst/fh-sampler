#include "SamplerCore.h"
#include "KeyAnalyzer.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <signalsmith-stretch/signalsmith-stretch.h>
#include <algorithm>
#include <numeric>
#include <random>

namespace fhs
{
    namespace
    {
        constexpr int fftOrder = 10, fftSize = 1 << fftOrder;   // Analyse-STFT 1024, Hop 256 (= Wellenform-Block)
        constexpr double maxFileSeconds = 20.0 * 60.0;

        /** Mono-Summe der Quelle. */
        std::vector<float> monoOf (const Source& s)
        {
            const int n = s.audio.getNumSamples();
            std::vector<float> m ((size_t) n);
            const float* l = s.audio.getReadPointer (0);
            const float* r = s.audio.getReadPointer (1);
            for (int i = 0; i < n; ++i)
                m[(size_t) i] = 0.5f * (l[i] + r[i]);
            return m;
        }

        /** Hüllkurve ohne gleitenden Mittelwert (0,5 s), nur positive Anteile - Grundlage für Tempo und Phase. */
        std::vector<float> onsetDetail (const Analysis& a)
        {
            const auto& e = a.envelope;
            const int n = (int) e.size();
            std::vector<float> o ((size_t) n, 0.0f);
            if (n == 0)
                return o;
            const double rate = a.sampleRate / a.envelopeHop;
            const int half = juce::jmax (1, (int) (0.25 * rate));
            std::vector<double> prefix ((size_t) n + 1, 0.0);
            for (int i = 0; i < n; ++i)
                prefix[(size_t) i + 1] = prefix[(size_t) i] + e[(size_t) i];
            for (int i = 0; i < n; ++i)
            {
                const int lo = juce::jmax (0, i - half), hi = juce::jmin (n, i + half + 1);
                const double mean = (prefix[(size_t) hi] - prefix[(size_t) lo]) / (hi - lo);
                o[(size_t) i] = juce::jmax (0.0f, (float) (e[(size_t) i] - mean));
            }
            return o;
        }

        float sampleAt (const std::vector<float>& o, double pos)
        {
            const int i = (int) std::floor (pos);
            if (i < 0 || i + 1 >= (int) o.size())
                return 0.0f;
            const float f = (float) (pos - i);
            return o[(size_t) i] * (1.0f - f) + o[(size_t) i + 1] * f;
        }

        /** Wie gut ein Schlagraster mit Periode period (Hüllkurven-Frames) auf die Einsätze passt (beste Phase). */
        double combScore (const std::vector<float>& o, double period, double* bestPhase = nullptr)
        {
            const int n = (int) o.size();
            double best = 0.0, bestP = 0.0;
            const double step = juce::jmax (0.5, period / 96.0);
            for (double ph = 0.0; ph < period; ph += step)
            {
                double s = 0.0;
                int count = 0;
                for (double t = ph; t < n - 1; t += period, ++count)
                    s += sampleAt (o, t);
                if (count > 0)
                    s /= count;
                if (s > best) { best = s; bestP = ph; }
            }
            if (bestPhase != nullptr)
                *bestPhase = bestP;
            return best;
        }
    }

    juce::String noteName (int midiNote)
    {
        static const char* names[] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return juce::String (names[((midiNote % 12) + 12) % 12]) + juce::String (midiNote / 12);
    }

    juce::String keyName (int key)
    {
        if (key < 0)
            return "-";
        static const char* names[] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        return juce::String (names[keyfind::tonicOf (key)]) + (keyfind::isMinor (key) ? "m" : "");
    }

    juce::int64 dragTarget (double sample, bool snapToBar, const Grid& grid, juce::int64 lo, juce::int64 hi)
    {
        if (snapToBar && grid.valid())
        {
            // nächster Takt; liegt er außerhalb, der nächste Takt, der noch hineinpasst
            double s = grid.nearestBar (sample);
            if (s < (double) lo) s += grid.barLength() * std::ceil (((double) lo - s) / grid.barLength());
            if (s > (double) hi) s -= grid.barLength() * std::ceil ((s - (double) hi) / grid.barLength());
            if (s >= (double) lo && s <= (double) hi)
                return (juce::int64) std::llround (s);
        }
        return juce::jlimit (lo, hi, (juce::int64) std::llround (sample));
    }

    //==============================================================================
    SourcePtr readAudioFile (const juce::File& file, juce::String& error)
    {
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
        if (reader == nullptr)
        {
            error = "error.read";
            return {};
        }
        if (reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        {
            error = "error.empty";
            return {};
        }
        const auto len = (int) juce::jmin<juce::int64> (reader->lengthInSamples, (juce::int64) (maxFileSeconds * reader->sampleRate));
        auto src = std::make_shared<Source>();
        src->sampleRate = reader->sampleRate;
        src->path = file.getFullPathName();
        src->name = file.getFileName();
        src->audio.setSize (2, len);
        const bool stereo = reader->numChannels > 1;
        reader->read (&src->audio, 0, len, 0, true, stereo);
        if (! stereo)
            src->audio.copyFrom (1, 0, src->audio, 0, 0, len);
        return src;
    }

    SourcePtr makeSource (const juce::AudioBuffer<float>& audio, double sampleRate, const juce::String& name)
    {
        auto src = std::make_shared<Source>();
        src->sampleRate = sampleRate;
        src->name = name;
        src->audio.setSize (2, audio.getNumSamples());
        for (int c = 0; c < 2; ++c)
            src->audio.copyFrom (c, 0, audio, juce::jmin (c, audio.getNumChannels() - 1), 0, audio.getNumSamples());
        return src;
    }

    //==============================================================================
    Analysis analyseAudio (const Source& s)
    {
        Analysis a;
        a.sampleRate = s.sampleRate;
        a.length = s.length();
        a.envelopeHop = WaveSummary::blockSize;
        const auto mono = monoOf (s);
        const int n = (int) mono.size();
        if (n == 0)
            return a;

        // 1. Tonart (Code aus FH Key Finder)
        {
            keyfind::KeyAnalyzer ka;
            ka.prepare (s.sampleRate, s.seconds() + 10.0);
            for (int i = 0; i < n; i += 4096)
                ka.push (mono.data() + i, juce::jmin (4096, n - i));
            const auto r = ka.analyse (0.0);
            if (r.valid || r.key >= 0)
            {
                a.key = r.key;
                a.keyConfidence = r.confidence;
                a.keyOptions.push_back ({ r.key, r.probability[(size_t) r.key], 0 });
                const int rel = keyfind::relativeKey (r.key);
                a.keyOptions.push_back ({ rel, r.probability[(size_t) rel], 1 });
                for (const auto& c : r.top (4))
                    if (c.key != r.key && c.key != rel)
                    {
                        a.keyOptions.push_back ({ c.key, c.probability, 2 });
                        break;
                    }
            }
        }

        // 2. Eine STFT (1024 / Hop 256) für Onset-Hüllkurve (Spektralfluss, log) und Farbe der Wellenform
        const int hop = a.envelopeHop;
        const int blocks = (n + hop - 1) / hop;
        juce::dsp::FFT fft (fftOrder);
        std::vector<float> window ((size_t) fftSize), work ((size_t) fftSize * 2), prev ((size_t) fftSize / 2 + 1, 0.0f);
        for (int i = 0; i < fftSize; ++i)
            window[(size_t) i] = (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / fftSize));
        const int bins = fftSize / 2;
        const double binHz = s.sampleRate / fftSize;
        const int maxBin = juce::jmin (bins, (int) (16000.0 / binHz));
        std::vector<float> logF ((size_t) bins + 1, 0.0f);
        for (int b = 1; b <= bins; ++b)
            logF[(size_t) b] = (float) std::log2 (b * binHz);
        const float cLo = std::log2 (120.0f), cHi = std::log2 (5000.0f);

        a.envelope.assign ((size_t) blocks, 0.0f);
        a.lowEnvelope.assign ((size_t) blocks, 0.0f);
        const int lowBin = juce::jmax (2, (int) (250.0 / binHz));
        a.wave.lo.assign ((size_t) blocks, 0.0f);
        a.wave.hi.assign ((size_t) blocks, 0.0f);
        a.wave.centroid.assign ((size_t) blocks, 0.0f);
        a.wave.energy.assign ((size_t) blocks, 0.0f);
        for (int b = 0; b < blocks; ++b)
        {
            const int from = b * hop, to = juce::jmin (n, from + hop);
            float lo = 0.0f, hi = 0.0f;
            double sq = 0.0;
            for (int i = from; i < to; ++i)
            {
                const float v = mono[(size_t) i];
                lo = juce::jmin (lo, v); hi = juce::jmax (hi, v);
                sq += (double) v * v;
            }
            a.wave.lo[(size_t) b] = lo;
            a.wave.hi[(size_t) b] = hi;
            a.wave.energy[(size_t) b] = (float) std::sqrt (sq / juce::jmax (1, to - from));

            // Frame zentriert auf den Block
            const int start = from + hop / 2 - fftSize / 2;
            std::fill (work.begin(), work.end(), 0.0f);
            for (int i = 0; i < fftSize; ++i)
            {
                const int k = start + i;
                if (k >= 0 && k < n)
                    work[(size_t) i] = mono[(size_t) k] * window[(size_t) i];
            }
            fft.performFrequencyOnlyForwardTransform (work.data(), true);
            double flux = 0.0, lowFlux = 0.0, wsum = 0.0, csum = 0.0;
            for (int k = 1; k < maxBin; ++k)
            {
                const float mag = work[(size_t) k];
                const float lm = std::log1p (100.0f * mag);
                const float d = juce::jmax (0.0f, lm - prev[(size_t) k]);
                flux += d;
                if (k < lowBin) lowFlux += d;
                prev[(size_t) k] = lm;
                wsum += mag;
                csum += mag * logF[(size_t) k];
            }
            a.envelope[(size_t) b] = (float) flux;
            a.lowEnvelope[(size_t) b] = (float) lowFlux;
            const float centroid = wsum > 1.0e-9 ? (float) (csum / wsum) : cLo;
            a.wave.centroid[(size_t) b] = juce::jlimit (0.0f, 1.0f, (centroid - cLo) / (cHi - cLo));
        }

        // Farbe relativ zur Datei: 5. bis 95. Perzentil des Schwerpunkts auf die 6 Bänder verteilen
        // (sonst ist ein basslastiger Song durchgehend rot)
        if (blocks > 8)
        {
            std::vector<float> sorted;
            sorted.reserve ((size_t) blocks);
            float maxE = 0.0f;
            for (auto e : a.wave.energy) maxE = juce::jmax (maxE, e);
            for (int b = 0; b < blocks; ++b)
                if (a.wave.energy[(size_t) b] > 0.05f * maxE)
                    sorted.push_back (a.wave.centroid[(size_t) b]);
            if (sorted.size() > 8)
            {
                std::sort (sorted.begin(), sorted.end());
                const float lo = sorted[sorted.size() / 20], hi = sorted[sorted.size() * 19 / 20];
                if (hi - lo > 0.02f)
                    for (auto& c : a.wave.centroid)
                        c = juce::jlimit (0.0f, 1.0f, (c - lo) / (hi - lo));
            }
        }

        // 3. Transienten: Spitzen der Hüllkurve über einer gleitenden Schwelle, mindestens 45 ms Abstand
        {
            const auto& e = a.envelope;
            const double rate = s.sampleRate / hop;
            const int w = juce::jmax (2, (int) (0.1 * rate));
            const int minGap = juce::jmax (1, (int) (0.045 * rate));
            const float global = e.empty() ? 0.0f : *std::max_element (e.begin(), e.end());
            int last = -minGap;
            for (int i = 0; i + 1 < (int) e.size(); ++i)
            {
                // Spitze (am Dateianfang zählt auch Frame 0: ein Einsatz genau bei 0 ist bei Loops die Regel)
                if ((i > 0 && e[(size_t) i] < e[(size_t) i - 1]) || e[(size_t) i] < e[(size_t) i + 1])
                    continue;
                double mean = 0.0;
                int cnt = 0;
                bool isMax = true;
                for (int k = juce::jmax (0, i - w); k <= juce::jmin ((int) e.size() - 1, i + w); ++k)
                {
                    mean += e[(size_t) k];
                    ++cnt;
                    if (std::abs (k - i) <= 3 && e[(size_t) k] > e[(size_t) i])
                        isMax = false;
                }
                mean /= juce::jmax (1, cnt);
                if (! isMax || e[(size_t) i] < 1.4 * mean + 0.04f * global || i - last < minGap)
                    continue;

                // Genau: im Signal ab etwas vor dem Frame bis zur Spitze die Stelle suchen, an der der Pegel ansteigt
                const int centre = i * hop + hop / 2;
                const int lo = juce::jmax (0, centre - fftSize / 2 - hop), hi = juce::jmin (n - 1, centre + hop);
                float peak = 0.0f;
                for (int k = lo; k <= hi; ++k)
                    peak = juce::jmax (peak, std::abs (mono[(size_t) k]));
                int pos = centre;
                // Grundpegel vor dem Einsatz
                float floorLevel = 0.0f;
                for (int k = lo; k < juce::jmin (hi, lo + 64); ++k)
                    floorLevel = juce::jmax (floorLevel, std::abs (mono[(size_t) k]));
                const float thr = juce::jmax (floorLevel * 1.5f, 0.2f * peak);
                for (int k = lo; k <= hi; ++k)
                    if (std::abs (mono[(size_t) k]) >= thr) { pos = k; break; }
                pos = juce::jmax (0, pos - (int) (0.0007 * s.sampleRate));   // kurzer Vorlauf, Anschlag bleibt ganz
                if (! a.onsets.empty() && pos <= a.onsets.back())
                    continue;
                a.onsets.push_back (pos);
                a.onsetStrength.push_back (e[(size_t) i] / juce::jmax (1.0e-9f, global));
                last = i;
            }
        }

        // 4. Tempo und Taktanfang
        float conf = 0.0f;
        a.bpm = searchTempo (a, 70.0, 180.0, &conf);
        a.bpmConfidence = conf;
        a.offset = findBarOffset (a, a.bpm);
        return a;
    }

    double searchTempo (const Analysis& a, double minBpm, double maxBpm, float* confidence)
    {
        const auto o = onsetDetail (a);
        const int n = (int) o.size();
        const double rate = a.sampleRate / a.envelopeHop;
        const double seconds = a.length / a.sampleRate;
        const double centreBpm = std::sqrt (minBpm * maxBpm);
        if (confidence != nullptr)
            *confidence = 0.0f;
        if (n < (int) (1.0 * rate))
            return centreBpm;

        // Grob: Autokorrelation (wie FH Key Finder), Wertung mit Doppelperiode, sanfte Vorliebe zur Mitte des Bereichs
        const int minLag = juce::jmax (1, (int) std::floor (rate * 60.0 / maxBpm));
        const int maxLag = (int) std::ceil (rate * 60.0 / minBpm);
        std::vector<double> acf ((size_t) (2 * maxLag + 2), 0.0);
        double zero = 0.0;
        for (int i = 0; i < n; ++i)
            zero += (double) o[(size_t) i] * o[(size_t) i];
        if (zero <= 1.0e-12)
            return centreBpm;
        for (int lag = 1; lag < (int) acf.size() && lag < n; ++lag)
        {
            double sum = 0.0;
            for (int i = lag; i < n; ++i)
                sum += (double) o[(size_t) i] * o[(size_t) (i - lag)];
            acf[(size_t) lag] = sum / (n - lag) * n;
        }
        int bestLag = -1;
        double bestScore = -1.0;
        for (int lag = minLag; lag <= maxLag; ++lag)
        {
            const double bpm = 60.0 * rate / lag;
            if (bpm < minBpm - 1.0e-9 || bpm > maxBpm + 1.0e-9)
                continue;
            const double prior = std::exp (-0.5 * std::pow (std::log2 (bpm / centreBpm) / 0.8, 2.0));
            const double v = acf[(size_t) lag] + (2 * lag < (int) acf.size() ? 0.5 * acf[(size_t) (2 * lag)] : 0.0);
            if (v * prior > bestScore)
            {
                bestScore = v * prior;
                bestLag = lag;
            }
        }
        if (bestLag < 0)
            return centreBpm;
        double bpm = 60.0 * rate / bestLag;
        if (confidence != nullptr)
            *confidence = (float) juce::jlimit (0.0, 1.0, acf[(size_t) bestLag] / zero);

        // Fein: Kammraster über die ganze Datei (genau auch bei langen Songs), +-4 % um den groben Wert
        {
            double best = -1.0, bestBpm = bpm;
            const double step = juce::jmax (0.005, bpm * 0.0002);
            for (double b = bpm * 0.96; b <= bpm * 1.04; b += step)
            {
                if (b < minBpm || b > maxBpm)
                    continue;
                const double sc = combScore (o, 60.0 * rate / b);
                if (sc > best) { best = sc; bestBpm = b; }
            }
            bpm = bestBpm;
        }

        // Loops: passt die Länge fast genau auf ganze Takte, ist genau diese Länge das Tempo
        if (seconds > 1.0 && seconds < 60.0)
        {
            const double bars = std::round (seconds * bpm / 240.0);
            if (bars >= 1.0)
            {
                const double exact = bars * 240.0 / seconds;
                if (std::abs (exact - bpm) / bpm < 0.025 && exact >= minBpm && exact <= maxBpm)
                    bpm = exact;
            }
        }
        return bpm;
    }

    double findBarOffset (const Analysis& a, double bpm)
    {
        if (bpm <= 1.0 || a.length <= 0)
            return 0.0;
        const auto o = onsetDetail (a);
        const double rate = a.sampleRate / a.envelopeHop;
        const double beat = 60.0 / bpm * a.sampleRate;
        const double bar = beat * 4.0;

        // Schlagphase aus dem Kammraster
        double phase = 0.0;
        combScore (o, 60.0 * rate / bpm, &phase);
        // Schlag oder Offbeat? Breitbandige Hi-Hats gewinnen im Spektralfluss oft - der Bassbereich entscheidet
        {
            const double period = 60.0 * rate / bpm;
            double on = 0.0, off = 0.0;
            for (double t = phase; t < (double) a.lowEnvelope.size() - 1; t += period)
            {
                on += sampleAt (a.lowEnvelope, t);
                off += sampleAt (a.lowEnvelope, t + period * 0.5);
            }
            if (off > 1.3 * on)
                phase = std::fmod (phase + period * 0.5, period);
        }
        double beatPhase = phase * a.envelopeHop;   // Samples (Frame-Mitte ~ Einsatz)

        // Taktanfang: der erste kräftige Einsatz AUF dem Schlagraster legt fest, welcher Schlag die Eins ist
        // (Einsätze dazwischen, z.B. Hi-Hats auf den Achteln, zählen nicht)
        double anchor = beatPhase;
        float strongest = 0.0f;
        for (auto v : a.onsetStrength)
            strongest = juce::jmax (strongest, v);
        for (size_t i = 0; i < a.onsets.size(); ++i)
        {
            const double pos = (double) a.onsets[i];
            const double dist = pos - (beatPhase + std::round ((pos - beatPhase) / beat) * beat);
            if (a.onsetStrength[i] >= 0.35f * strongest && std::abs (dist) < 0.12 * beat)
            {
                anchor = pos;
                break;
            }
        }
        // Schlagraster auf den Anker ziehen, wenn er nah genug am Raster liegt (sonst Raster behalten)
        const double toGrid = anchor - (beatPhase + std::round ((anchor - beatPhase) / beat) * beat);
        if (std::abs (toGrid) < 0.12 * beat)
            beatPhase += toGrid;
        double offset = beatPhase + std::round ((anchor - beatPhase) / beat) * beat;
        // kleinster nicht-negativer Taktanfang
        offset -= std::floor (offset / bar) * bar;
        if (offset > bar - 0.02 * beat)
            offset -= bar;
        return juce::jmax (0.0, offset);
    }

    //==============================================================================
    namespace
    {
        std::vector<Slice> withEnds (std::vector<juce::int64> starts, juce::int64 length, double maxLen)
        {
            std::sort (starts.begin(), starts.end());
            starts.erase (std::unique (starts.begin(), starts.end()), starts.end());
            std::vector<Slice> out;
            for (size_t i = 0; i < starts.size(); ++i)
            {
                juce::int64 end = i + 1 < starts.size() ? starts[i + 1] : length;
                end = juce::jmin (end, starts[i] + (juce::int64) maxLen, length);
                if (end > starts[i])
                    out.push_back ({ starts[i], end });
            }
            return out;
        }

        /** Fehlende Pads: längste Ausschnitte halbieren, bis count erreicht ist (oder nichts mehr geht). */
        void fillUp (std::vector<Slice>& s, int count, juce::int64 minLen)
        {
            while ((int) s.size() < count && ! s.empty())
            {
                auto it = std::max_element (s.begin(), s.end(), [] (const Slice& x, const Slice& y)
                                            { return x.end - x.start < y.end - y.start; });
                if (it->end - it->start < 2 * minLen)
                    break;
                const auto mid = it->start + (it->end - it->start) / 2;
                const Slice second { mid, it->end };
                it->end = mid;
                s.insert (it + 1, second);
            }
        }
    }

    std::vector<Slice> autoSlice (SliceMode mode, int count, const Analysis& a, const Grid& g, juce::uint32 seed)
    {
        std::vector<Slice> out;
        const auto len = a.length;
        if (len <= 0 || count <= 0)
            return out;
        const double beat = g.valid() ? g.beatLength() : a.sampleRate * 0.5;
        const double bar = beat * g.beatsPerBar;
        const auto minLen = (juce::int64) (0.03 * a.sampleRate);

        switch (mode)
        {
            case SliceMode::transients:
            {
                // die kräftigsten Einsätze mit Mindestabstand, dann zeitlich; Ende = nächster Einsatz
                std::vector<size_t> order (a.onsets.size());
                std::iota (order.begin(), order.end(), size_t { 0 });
                std::stable_sort (order.begin(), order.end(), [&] (size_t x, size_t y) { return a.onsetStrength[x] > a.onsetStrength[y]; });
                const double gap = juce::jmax (0.06 * a.sampleRate, (double) len / (count * 6.0));
                std::vector<juce::int64> picked;
                for (auto i : order)
                {
                    if ((int) picked.size() >= count)
                        break;
                    const auto p = a.onsets[i];
                    bool ok = true;
                    for (auto q : picked)
                        if (std::abs ((double) (p - q)) < gap) { ok = false; break; }
                    if (ok)
                        picked.push_back (p);
                }
                if (picked.empty())
                    picked.push_back (0);
                out = withEnds (picked, len, 2.0 * bar);
                fillUp (out, count, minLen);
                break;
            }
            case SliceMode::grid:
            {
                const double total = (double) len - g.offset;
                double stepBeats = std::pow (2.0, std::ceil (std::log2 (juce::jmax (1.0e-6, total / beat / count))));
                stepBeats = juce::jlimit (0.25, 64.0, stepBeats);
                std::vector<juce::int64> starts;
                for (int i = 0; i < count; ++i)
                {
                    const double s = g.offset + i * stepBeats * beat;
                    if (s >= (double) len - minLen)
                        break;
                    starts.push_back ((juce::int64) std::llround (s));
                }
                out = withEnds (starts, len, stepBeats * beat);
                break;
            }
            case SliceMode::finds:
            {
                // Kandidaten: Einsätze mit Länge bis zum nächsten (1/2 Schlag .. 1 Takt), Lautheit und Klangfarbe
                struct Cand { juce::int64 s, e; float score, tone, loud; };
                std::vector<Cand> cands;
                for (size_t i = 0; i < a.onsets.size(); ++i)
                {
                    const auto s = a.onsets[i];
                    juce::int64 e = i + 1 < a.onsets.size() ? a.onsets[i + 1] : len;
                    e = juce::jlimit (s + (juce::int64) (0.5 * beat), s + (juce::int64) bar, juce::jmax (e, s + (juce::int64) (0.5 * beat)));
                    e = juce::jmin (e, len);
                    if (e - s < minLen)
                        continue;
                    double en = 0.0, tone = 0.0, w = 0.0;
                    for (auto b = (int) (s / a.envelopeHop); b < juce::jmin (a.wave.numBlocks(), (int) (e / a.envelopeHop)); ++b)
                    {
                        const float x = a.wave.energy[(size_t) b];
                        en += x; tone += x * a.wave.centroid[(size_t) b]; w += x;
                    }
                    const int nb = juce::jmax (1, (int) ((e - s) / a.envelopeHop));
                    cands.push_back ({ s, e, a.onsetStrength[i], w > 1.0e-9 ? (float) (tone / w) : 0.5f, (float) (en / nb) });
                }
                float maxLoud = 1.0e-9f;
                for (auto& c : cands) maxLoud = juce::jmax (maxLoud, c.loud);
                std::vector<Cand> picked;
                std::vector<bool> used (cands.size(), false);
                while ((int) picked.size() < count)
                {
                    int best = -1;
                    double bestV = -1.0;
                    for (size_t i = 0; i < cands.size(); ++i)
                    {
                        if (used[i]) continue;
                        const auto& c = cands[i];
                        bool overlaps = false;
                        double dist = 1.0;
                        for (auto& p : picked)
                        {
                            if (c.s < p.e && p.s < c.e) { overlaps = true; break; }
                            const double d = std::hypot (c.tone - p.tone, 0.5 * (c.loud - p.loud) / maxLoud);
                            dist = juce::jmin (dist, d);
                        }
                        if (overlaps) continue;
                        const double v = (0.4 + c.score) * (0.3 + c.loud / maxLoud) * (0.15 + dist);
                        if (v > bestV) { bestV = v; best = (int) i; }
                    }
                    if (best < 0) break;
                    used[(size_t) best] = true;
                    picked.push_back (cands[(size_t) best]);
                }
                // Pads von tief nach hoch (Kick zuerst, Hi-Hat später)
                std::stable_sort (picked.begin(), picked.end(), [] (const Cand& x, const Cand& y) { return x.tone < y.tone; });
                for (auto& p : picked)
                    out.push_back ({ p.s, p.e });
                if (out.empty())
                    return autoSlice (SliceMode::grid, count, a, g, seed);
                break;
            }
            case SliceMode::random:
            {
                std::mt19937 rng (seed);
                std::uniform_real_distribution<double> u (0.0, 1.0);
                // Startpunkte: Einsätze, wenn genug da sind, sonst Achtel im Raster
                std::vector<juce::int64> pool (a.onsets.begin(), a.onsets.end());
                if ((int) pool.size() < count)
                    for (double s = g.offset; s < (double) len - minLen; s += beat * 0.5)
                        pool.push_back ((juce::int64) std::llround (s));
                for (int i = 0; i < count && ! pool.empty(); ++i)
                {
                    const auto s = pool[(size_t) juce::jlimit (0, (int) pool.size() - 1, (int) (u (rng) * pool.size()))];
                    const double lenBeats = std::pow (2.0, std::floor (u (rng) * 4.0) - 1.0);   // 1/2, 1, 2, 4 Schläge
                    const auto e = juce::jmin (len, s + (juce::int64) (lenBeats * beat));
                    if (e - s >= minLen)
                        out.push_back ({ s, e });
                }
                std::stable_sort (out.begin(), out.end(), [] (const Slice& x, const Slice& y) { return x.start < y.start; });
                break;
            }
        }
        if ((int) out.size() > count)
            out.resize ((size_t) count);
        return out;
    }

    //==============================================================================
    float filterCutoff (float knob, bool& lowpass, bool& active)
    {
        active = std::abs (knob) > 0.02f;
        lowpass = knob < 0.0f;
        if (! active)
            return 0.0f;
        const float x = (std::abs (knob) - 0.02f) / 0.98f;
        return lowpass ? 20000.0f * std::pow (60.0f / 20000.0f, x)
                       : 20.0f * std::pow (8000.0f / 20.0f, x);
    }

    juce::String positionName (juce::int64 start, const Grid& g)
    {
        if (! g.valid())
            return {};
        const int bar = g.barIndexAt ((double) start);
        const double inBar = ((double) start - g.barStart (bar)) / g.beatLength() + 1.0e-3;
        const int beat = juce::jlimit (0, g.beatsPerBar - 1, (int) std::floor (inBar));
        const int sixteenth = juce::jlimit (0, 3, (int) std::floor ((inBar - beat) * 4.0));
        auto name = juce::String (juce::jmax (0, bar + 1)) + "." + juce::String (beat + 1);
        return sixteenth > 0 ? name + "." + juce::String (sixteenth + 1) : name;   // "2.3" oder "2.3.3" (Sechzehntel)
    }

    Rendered::Ptr renderPad (const SourcePtr& source, const RenderSpec& spec)
    {
        Rendered::Ptr r (new Rendered());
        r->spec = spec;
        r->keepAlive = source;
        r->sampleRate = source != nullptr ? source->sampleRate : 44100.0;
        if (source == nullptr)
            return r;
        const auto start = juce::jlimit<juce::int64> (0, source->length(), spec.start);
        const auto end = juce::jlimit<juce::int64> (start, source->length(), spec.end);
        const int len = (int) (end - start);
        if (len <= 0)
            return r;

        const double speed0 = juce::jlimit (0.05, 20.0, spec.speed);
        if (std::abs (speed0 - 1.0) < 1.0e-5 && std::abs (spec.semitones) < 1.0e-5 && ! spec.reverse && start == 0 && end == source->length())
        {
            r->external = &source->audio;   // ganze Datei unverändert: auf die Quelle zeigen (keepAlive hält sie)
            return r;
        }

        juce::AudioBuffer<float> in (2, len);
        for (int c = 0; c < 2; ++c)
        {
            in.copyFrom (c, 0, source->audio, c, (int) start, len);
            if (spec.reverse)
                std::reverse (in.getWritePointer (c), in.getWritePointer (c) + len);
        }

        const double speed = juce::jlimit (0.05, 20.0, spec.speed);
        const bool plain = std::abs (speed - 1.0) < 1.0e-5 && std::abs (spec.semitones) < 1.0e-5;
        if (plain)
        {
            r->audio = std::move (in);
            return r;
        }

        if (spec.keepTempo)
        {
            // Time-Stretch und Tonhöhe getrennt: Signalsmith Stretch (MIT), ganzer Ausschnitt in einem Rutsch
            signalsmith::stretch::SignalsmithStretch<float> st (12345);
            st.presetDefault (2, (float) r->sampleRate);
            st.setTransposeSemitones ((float) spec.semitones);
            const int outLen = juce::jmax (1, (int) std::llround (len / speed));
            // zu kurze Ausschnitte mit Stille auffüllen (exact braucht mindestens eine Blocklänge)
            const int need = st.outputSeekLength ((float) speed) + 1;
            const int padded = juce::jmax (len, need);
            juce::AudioBuffer<float> src (2, padded);
            src.clear();
            for (int c = 0; c < 2; ++c)
                src.copyFrom (c, 0, in, c, 0, len);
            const int paddedOut = juce::jmax (outLen, (int) std::llround (padded / speed));
            juce::AudioBuffer<float> out (2, paddedOut);
            out.clear();
            std::vector<const float*> ip { src.getReadPointer (0), src.getReadPointer (1) };
            std::vector<float*> op { out.getWritePointer (0), out.getWritePointer (1) };
            st.exact (ip.data(), padded, op.data(), paddedOut);
            r->audio.setSize (2, outLen);
            for (int c = 0; c < 2; ++c)
                r->audio.copyFrom (c, 0, out, c, 0, outLen);
        }
        else
        {
            // Varispeed: Tonhöhe und Tempo zusammen (wie Plattenspieler), kubisch interpoliert
            const double factor = speed * std::pow (2.0, spec.semitones / 12.0);
            const int outLen = juce::jmax (1, (int) std::floor ((len - 1) / factor) + 1);
            r->audio.setSize (2, outLen);
            for (int c = 0; c < 2; ++c)
            {
                const float* x = in.getReadPointer (c);
                float* y = r->audio.getWritePointer (c);
                for (int i = 0; i < outLen; ++i)
                {
                    const double pos = i * factor;
                    const int k = (int) pos;
                    const float f = (float) (pos - k);
                    auto at = [&] (int j) { return x[juce::jlimit (0, len - 1, j)]; };
                    const float xm = at (k - 1), x0 = at (k), x1 = at (k + 1), x2 = at (k + 2);
                    // Catmull-Rom
                    y[i] = x0 + 0.5f * f * (x1 - xm + f * (2.0f * xm - 5.0f * x0 + 4.0f * x1 - x2 + f * (3.0f * (x0 - x1) + x2 - xm)));
                }
            }
        }
        return r;
    }
}
