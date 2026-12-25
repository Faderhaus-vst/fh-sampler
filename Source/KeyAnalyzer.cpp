#include "KeyAnalyzer.h"
#include <algorithm>
#include <cmath>
#include <complex>

namespace keyfind
{
    namespace
    {
        constexpr double twoPi = juce::MathConstants<double>::twoPi;
        constexpr double minHz = 50.0, maxHz = 2100.0;
        constexpr float harmonicDecay = 0.55f;
        constexpr float softmaxGain = 12.0f;   // Korrelation -> Wahrscheinlichkeit
        constexpr double switchPenalty = 1.2;  // Zeitleiste: Kosten eines Tonartwechsels (Summe der Korrelationen)

        std::array<float, 12> buildProfile (bool minor)
        {
            // Krumhansl & Kessler (1982) und Temperley (2007, Kostka-Payne), ab Grundton
            static constexpr float kkMajor[] { 6.35f, 2.23f, 3.48f, 2.33f, 4.38f, 4.09f, 2.52f, 5.19f, 2.39f, 3.66f, 2.29f, 2.88f };
            static constexpr float kkMinor[] { 6.33f, 2.68f, 3.52f, 5.38f, 2.60f, 3.53f, 2.54f, 4.75f, 3.98f, 2.69f, 3.34f, 3.17f };
            static constexpr float tMajor[]  { 0.748f, 0.060f, 0.488f, 0.082f, 0.670f, 0.460f, 0.096f, 0.715f, 0.104f, 0.366f, 0.057f, 0.400f };
            static constexpr float tMinor[]  { 0.712f, 0.084f, 0.474f, 0.618f, 0.049f, 0.460f, 0.105f, 0.747f, 0.404f, 0.067f, 0.133f, 0.330f };
            const float* kk = minor ? kkMinor : kkMajor;
            const float* t = minor ? tMinor : tMajor;
            float sk = 0.0f, st = 0.0f;
            for (int i = 0; i < 12; ++i) { sk += kk[i]; st += t[i]; }

            std::array<float, 12> base {}, expanded {};
            for (int i = 0; i < 12; ++i)
                base[(size_t) i] = 0.5f * (kk[i] / sk + t[i] / st);

            // Obertöne 1..6 jeder Note: Oktave, Quinte, Oktave, große Terz, Quinte (Gómez 2006)
            static constexpr int interval[] { 0, 0, 7, 0, 4, 7 };
            for (int n = 0; n < 12; ++n)
            {
                float w = 1.0f;
                for (int h = 0; h < 6; ++h, w *= harmonicDecay)
                    expanded[(size_t) ((n + interval[h]) % 12)] += base[(size_t) n] * w;
            }
            return expanded;
        }

        float pearson (const std::array<float, 12>& a, const float* b, int rotate)
        {
            double ma = 0.0, mb = 0.0;
            for (int i = 0; i < 12; ++i) { ma += a[(size_t) i]; mb += b[i]; }
            ma /= 12.0; mb /= 12.0;
            double num = 0.0, da = 0.0, db = 0.0;
            for (int i = 0; i < 12; ++i)
            {
                const double x = a[(size_t) ((i + rotate) % 12)] - ma, y = b[i] - mb;
                num += x * y; da += x * x; db += y * y;
            }
            if (da <= 1.0e-18 || db <= 1.0e-18)
                return 0.0f;
            return (float) (num / std::sqrt (da * db));
        }
    }

    const std::array<float, 12>& profile (bool minor)
    {
        static const auto major = buildProfile (false), minorP = buildProfile (true);
        return minor ? minorP : major;
    }

    std::array<float, numKeys> correlate (const std::array<float, 12>& chroma)
    {
        std::array<float, numKeys> r {};
        for (int k = 0; k < numKeys; ++k)
            r[(size_t) k] = pearson (chroma, profile (isMinor (k)).data(), tonicOf (k));
        return r;
    }

    std::vector<Candidate> Result::top (int n) const
    {
        std::vector<Candidate> all;
        for (int k = 0; k < numKeys; ++k)
            all.push_back ({ k, correlation[(size_t) k], probability[(size_t) k] });
        std::stable_sort (all.begin(), all.end(), [] (const Candidate& a, const Candidate& b) { return a.correlation > b.correlation; });
        all.resize ((size_t) juce::jlimit (0, numKeys, n));
        return all;
    }

    //==============================================================================
    KeyAnalyzer::KeyAnalyzer()
    {
        window.resize ((size_t) fftSize);
        for (int i = 0; i < fftSize; ++i)
            window[(size_t) i] = (float) (0.5 - 0.5 * std::cos (twoPi * i / fftSize));
        onsetWindow.resize ((size_t) onsetSize);
        for (int i = 0; i < onsetSize; ++i)
            onsetWindow[(size_t) i] = (float) (0.5 - 0.5 * std::cos (twoPi * i / onsetSize));
        work.assign ((size_t) fftSize * 2, 0.0f);
        onsetWork.assign ((size_t) onsetSize * 2, 0.0f);
        prepare (48000.0, 600.0);
    }

    void KeyAnalyzer::prepare (double newHostRate, double newMaxSeconds)
    {
        hostRate = newHostRate > 1000.0 ? newHostRate : 48000.0;
        maxSeconds = newMaxSeconds;
        factor = juce::jmax (1, (int) std::lround (hostRate / 11025.0));
        rate = hostRate / factor;

        // Tiefpass vor dem Heruntertasten: Grenze 90 % der neuen Nyquist-Frequenz, Blackman-Fenster
        const int taps = 16 * factor + 1;
        const double fc = 0.45 / factor;
        fir.assign ((size_t) taps, 0.0f);
        double sum = 0.0;
        for (int i = 0; i < taps; ++i)
        {
            const double x = i - (taps - 1) * 0.5;
            const double sinc = x == 0.0 ? 2.0 * fc : std::sin (twoPi * fc * x) / (juce::MathConstants<double>::pi * x);
            const double w = 0.42 - 0.5 * std::cos (twoPi * i / (taps - 1)) + 0.08 * std::cos (2.0 * twoPi * i / (taps - 1));
            fir[(size_t) i] = (float) (sinc * w);
            sum += sinc * w;
        }
        for (auto& c : fir)
            c = (float) (c / sum);
        reset();
    }

    void KeyAnalyzer::reset()
    {
        firHistory.assign (fir.size() * 2, 0.0f);
        firPos = 0;
        phase = 0;
        ring.assign ((size_t) fftSize, 0.0f);
        onsetRing.assign ((size_t) onsetSize, 0.0f);
        prevOnset.assign ((size_t) onsetSize / 2 + 1, 0.0f);
        ringPos = onsetPos = sinceHop = sinceOnsetHop = 0;
        decimatedCount = 0;
        frames.clear();
        onsets.clear();
        onsetStart = 0.0;
    }

    void KeyAnalyzer::push (const float* mono, int numSamples)
    {
        const int taps = (int) fir.size();
        for (int i = 0; i < numSamples; ++i)
        {
            float x = mono[i];
            if (! std::isfinite (x))
                x = 0.0f;
            x = juce::jlimit (-8.0f, 8.0f, x);
            firHistory[(size_t) firPos] = x;
            firHistory[(size_t) (firPos + taps)] = x;
            firPos = (firPos + 1) % taps;
            if (++phase >= factor)
            {
                phase = 0;
                // firHistory[firPos .. firPos + taps) = älteste .. neueste
                const float* h = firHistory.data() + firPos;
                float y = 0.0f;
                for (int k = 0; k < taps; ++k)
                    y += h[k] * fir[(size_t) (taps - 1 - k)];
                pushDecimated (y);
            }
        }
    }

    void KeyAnalyzer::pushDecimated (float x)
    {
        ring[(size_t) ringPos] = x;
        ringPos = (ringPos + 1) % fftSize;
        onsetRing[(size_t) onsetPos] = x;
        onsetPos = (onsetPos + 1) % onsetSize;
        ++decimatedCount;

        if (++sinceOnsetHop >= onsetHop)
        {
            sinceOnsetHop = 0;
            processOnset();
        }
        if (++sinceHop >= hop)
        {
            sinceHop = 0;
            if (decimatedCount >= fftSize / 2)
                processFrame();
        }
    }

    void KeyAnalyzer::processFrame()
    {
        // Frame in zeitlicher Reihenfolge, gefenstert
        double energy = 0.0;
        for (int i = 0; i < fftSize; ++i)
        {
            const float v = ring[(size_t) ((ringPos + i) % fftSize)];
            energy += (double) v * v;
            work[(size_t) i] = v * window[(size_t) i];
        }
        std::fill (work.begin() + fftSize, work.end(), 0.0f);
        fft.performFrequencyOnlyForwardTransform (work.data(), true);

        Frame f;
        f.time = (double) (decimatedCount - fftSize / 2) / rate;
        const double rms = std::sqrt (energy / fftSize);
        const double levelDb = 20.0 * std::log10 (rms + 1.0e-12);
        // Pegel-Gewicht: unter -60 dBFS zählt nichts, ab -30 dBFS voll
        f.weight = (float) juce::jlimit (0.0, 1.0, (levelDb + 60.0) / 30.0);
        ++frameCounter;

        if (f.weight > 0.0f)
        {
            const double binHz = rate / fftSize;
            const int lo = juce::jmax (2, (int) (minHz / binHz)), hi = juce::jmin (fftSize / 2 - 2, (int) (maxHz / binHz) + 1);
            float peakMax = 0.0f;
            for (int k = lo; k <= hi; ++k)
                peakMax = juce::jmax (peakMax, work[(size_t) k]);
            const float threshold = juce::jmax (peakMax * 0.003f, 1.0e-7f);

            double total = 0.0;
            for (int k = lo; k <= hi; ++k)
            {
                const float m = work[(size_t) k];
                if (m < threshold || m <= work[(size_t) (k - 1)] || m < work[(size_t) (k + 1)])
                    continue;
                const double a = std::log (work[(size_t) (k - 1)] + 1.0e-12), b = std::log (m + 1.0e-12),
                             c = std::log (work[(size_t) (k + 1)] + 1.0e-12);
                const double denom = a - 2.0 * b + c;
                const double p = std::abs (denom) > 1.0e-12 ? juce::jlimit (-0.5, 0.5, 0.5 * (a - c) / denom) : 0.0;
                const double hz = (k + p) * binHz;
                const double amp = std::exp (b - 0.25 * (a - c) * p);
                if (hz < minHz || hz > maxHz || ! std::isfinite (amp))
                    continue;

                // Halbtöne über C (A440-Raster), 10 Bins je Halbton, linear auf zwei Bins verteilt
                const double semis = 12.0 * std::log2 (hz / 440.0) + 9.0;
                double pos = std::fmod (semis * binsPerSemitone, (double) fineBins);
                if (pos < 0.0) pos += fineBins;
                const int b0 = (int) pos % fineBins;
                const double frac = pos - std::floor (pos);
                f.fine[(size_t) b0] += (float) (amp * (1.0 - frac));
                f.fine[(size_t) ((b0 + 1) % fineBins)] += (float) (amp * frac);
                total += amp;
            }
            if (total > 0.0)
                for (auto& v : f.fine)
                    v = (float) (v / total);
            else
                f.weight = 0.0f;
        }

        frames.push_back (f);
        trim();
    }

    void KeyAnalyzer::processOnset()
    {
        for (int i = 0; i < onsetSize; ++i)
            onsetWork[(size_t) i] = onsetRing[(size_t) ((onsetPos + i) % onsetSize)] * onsetWindow[(size_t) i];
        std::fill (onsetWork.begin() + onsetSize, onsetWork.end(), 0.0f);
        onsetFft.performFrequencyOnlyForwardTransform (onsetWork.data(), true);
        float flux = 0.0f;
        for (int k = 1; k <= onsetSize / 2; ++k)
        {
            const float m = std::log1p (100.0f * onsetWork[(size_t) k]);
            flux += juce::jmax (0.0f, m - prevOnset[(size_t) k]);
            prevOnset[(size_t) k] = m;
        }
        if (onsets.empty())
            onsetStart = (double) decimatedCount / rate;
        onsets.push_back (std::isfinite (flux) ? flux : 0.0f);
    }

    void KeyAnalyzer::trim()
    {
        if (maxSeconds <= 0.0)
            return;
        const double now = (double) decimatedCount / rate;
        while (! frames.empty() && frames.front().time < now - maxSeconds)
            frames.pop_front();
        const double onsetRate = rate / onsetHop;
        while (! onsets.empty() && onsetStart < now - maxSeconds)
        {
            onsets.pop_front();
            onsetStart += 1.0 / onsetRate;
        }
    }

    //==============================================================================
    std::array<float, 12> KeyAnalyzer::toChroma (const std::array<double, fineBins>& fine, double offsetBins)
    {
        // Jeder feine Bin zählt zur nächsten Tonklasse des verschobenen Rasters, dreieckig gewichtet (Mitte 1, Rand 0)
        std::array<float, 12> c {};
        for (int b = 0; b < fineBins; ++b)
        {
            if (fine[(size_t) b] <= 0.0)
                continue;
            const double pos = b - offsetBins;
            const double nearest = std::round (pos / binsPerSemitone);
            const double d = pos - nearest * binsPerSemitone;
            const double w = juce::jmax (0.0, 1.0 - std::abs (d) / (binsPerSemitone * 0.5));
            const int pc = (((int) nearest % 12) + 12) % 12;
            c[(size_t) pc] += (float) (fine[(size_t) b] * w);
        }
        return c;
    }

    Result KeyAnalyzer::analyse (double rangeSeconds) const
    {
        Result r;
        if (frames.empty())
            return r;

        const double end = frames.back().time;
        const double from = rangeSeconds > 0.0 ? end - rangeSeconds : -1.0e9;
        r.rangeStart = juce::jmax (frames.front().time, from);
        r.rangeEnd = end;

        std::array<double, fineBins> fine {};
        double weight = 0.0;
        int used = 0;
        for (const auto& f : frames)
        {
            if (f.time < from || f.weight <= 0.0f)
                continue;
            for (int b = 0; b < fineBins; ++b)
                fine[(size_t) b] += (double) f.fine[(size_t) b] * f.weight;
            weight += f.weight;
            ++used;
        }
        r.seconds = used * (double) hop / rate;
        estimateTempo (r, from);
        if (weight <= 1.0e-9)
            return r;

        // Stimmung: Kreismittel über die Halbton-Periode
        std::complex<double> z;
        double sum = 0.0;
        for (int b = 0; b < fineBins; ++b)
        {
            z += fine[(size_t) b] * std::polar (1.0, twoPi * b / binsPerSemitone);
            sum += fine[(size_t) b];
        }
        double offsetBins = sum > 0.0 && std::abs (z) > 1.0e-12 ? std::arg (z) / twoPi * binsPerSemitone : 0.0;
        // Mean-Shift zum Gipfel der gefalteten Verteilung
        const double sigma = 10.0 / (100.0 / binsPerSemitone);   // 10 Cent in Bins
        for (int iter = 0; iter < 10; ++iter)
        {
            double num = 0.0, den = 0.0;
            for (int b = 0; b < fineBins; ++b)
            {
                if (fine[(size_t) b] <= 0.0)
                    continue;
                double d = std::fmod (b - offsetBins, (double) binsPerSemitone);
                if (d < -binsPerSemitone * 0.5) d += binsPerSemitone;
                if (d >= binsPerSemitone * 0.5) d -= binsPerSemitone;
                const double w = fine[(size_t) b] * std::exp (-0.5 * (d / sigma) * (d / sigma));
                num += w * d;
                den += w;
            }
            if (den <= 1.0e-12)
                break;
            const double step = num / den;
            offsetBins += step;
            if (std::abs (step) < 1.0e-4)
                break;
        }
        offsetBins = std::fmod (offsetBins + binsPerSemitone * 1.5, (double) binsPerSemitone) - binsPerSemitone * 0.5;
        r.tuningCents = (float) (offsetBins * (100.0 / binsPerSemitone));
        r.tuningStrength = sum > 0.0 ? (float) juce::jlimit (0.0, 1.0, std::abs (z) / sum) : 0.0f;

        r.chroma = toChroma (fine, offsetBins);
        const float cmax = *std::max_element (r.chroma.begin(), r.chroma.end());
        if (cmax <= 0.0f)
            return r;
        for (auto& c : r.chroma)
            c /= cmax;

        r.correlation = correlate (r.chroma);
        const int best = (int) (std::max_element (r.correlation.begin(), r.correlation.end()) - r.correlation.begin());
        double norm = 0.0;
        for (int k = 0; k < numKeys; ++k)
            norm += std::exp (softmaxGain * (r.correlation[(size_t) k] - r.correlation[(size_t) best]));
        for (int k = 0; k < numKeys; ++k)
            r.probability[(size_t) k] = (float) (std::exp (softmaxGain * (r.correlation[(size_t) k] - r.correlation[(size_t) best])) / norm);

        r.key = best;
        r.confidence = r.probability[(size_t) best];
        r.valid = std::isfinite (r.confidence) && r.correlation[(size_t) best] > 0.0f;
        buildTimeline (r, juce::jmax (from, frames.front().time), offsetBins);
        return r;
    }

    void KeyAnalyzer::buildTimeline (Result& r, double from, double offsetBins) const
    {
        const int numBlocks = juce::jmax (1, (int) std::ceil ((r.rangeEnd - from + 1.0e-6) / blockSeconds));
        std::vector<std::array<double, fineBins>> blocks ((size_t) numBlocks);
        std::vector<double> blockWeight ((size_t) numBlocks, 0.0);
        for (const auto& f : frames)
        {
            if (f.time < from || f.weight <= 0.0f)
                continue;
            const int b = juce::jlimit (0, numBlocks - 1, (int) ((f.time - from) / blockSeconds));
            for (int i = 0; i < fineBins; ++i)
                blocks[(size_t) b][(size_t) i] += (double) f.fine[(size_t) i] * f.weight;
            blockWeight[(size_t) b] += f.weight;
        }

        // Fenster-Korrelationen je Block
        std::vector<std::array<float, numKeys>> score ((size_t) numBlocks);
        for (int b = 0; b < numBlocks; ++b)
        {
            std::array<double, fineBins> sum {};
            double w = 0.0;
            for (int j = juce::jmax (0, b - windowBlocks); j <= juce::jmin (numBlocks - 1, b + windowBlocks); ++j)
            {
                for (int i = 0; i < fineBins; ++i)
                    sum[(size_t) i] += blocks[(size_t) j][(size_t) i];
                w += blockWeight[(size_t) j];
            }
            score[(size_t) b] = w > 1.0e-9 ? correlate (toChroma (sum, offsetBins)) : std::array<float, numKeys> {};
        }

        // Viterbi: Summe der Korrelationen minus Strafe je Wechsel
        std::vector<std::array<int, numKeys>> back ((size_t) numBlocks);
        std::array<double, numKeys> dp {};
        for (int k = 0; k < numKeys; ++k)
            dp[(size_t) k] = score[0][(size_t) k] + (k == r.key ? 0.05 : 0.0);
        for (int b = 1; b < numBlocks; ++b)
        {
            const int bestPrev = (int) (std::max_element (dp.begin(), dp.end()) - dp.begin());
            std::array<double, numKeys> next {};
            for (int k = 0; k < numKeys; ++k)
            {
                const double stay = dp[(size_t) k], jump = dp[(size_t) bestPrev] - switchPenalty;
                back[(size_t) b][(size_t) k] = stay >= jump ? k : bestPrev;
                next[(size_t) k] = juce::jmax (stay, jump) + score[(size_t) b][(size_t) k];
            }
            dp = next;
        }
        std::vector<int> path ((size_t) numBlocks);
        path.back() = (int) (std::max_element (dp.begin(), dp.end()) - dp.begin());
        for (int b = numBlocks - 1; b > 0; --b)
            path[(size_t) (b - 1)] = back[(size_t) b][(size_t) path[(size_t) b]];

        r.timeline.clear();
        for (int b = 0; b < numBlocks; ++b)
        {
            const double s = from + b * blockSeconds, e = juce::jmin (r.rangeEnd, from + (b + 1) * blockSeconds);
            if (! r.timeline.empty() && r.timeline.back().key == path[(size_t) b])
                r.timeline.back().end = e;
            else
                r.timeline.push_back ({ s, e, path[(size_t) b] });
        }
    }

    void KeyAnalyzer::estimateTempo (Result& r, double from) const
    {
        const double onsetRate = rate / onsetHop;
        const int first = juce::jmax (0, (int) std::ceil ((from - onsetStart) * onsetRate));
        const int n = (int) onsets.size() - first;
        if (n < (int) (8.0 * onsetRate))
            return;

        // Hüllkurve: gleitenden Mittelwert (0,5 s) abziehen, nur positive Anteile
        std::vector<float> o ((size_t) n);
        const int half = (int) (0.25 * onsetRate);
        double run = 0.0;
        std::vector<double> prefix ((size_t) n + 1, 0.0);
        for (int i = 0; i < n; ++i)
            prefix[(size_t) i + 1] = prefix[(size_t) i] + onsets[(size_t) (first + i)];
        for (int i = 0; i < n; ++i)
        {
            const int a = juce::jmax (0, i - half), b = juce::jmin (n, i + half + 1);
            run = (prefix[(size_t) b] - prefix[(size_t) a]) / (b - a);
            o[(size_t) i] = juce::jmax (0.0f, (float) (onsets[(size_t) (first + i)] - run));
        }

        const int minLag = (int) std::floor (onsetRate * 60.0 / 200.0), maxLag = (int) std::ceil (onsetRate * 60.0 / 60.0);
        std::vector<double> acf ((size_t) (2 * maxLag + 2), 0.0);
        double zero = 0.0;
        for (int i = 0; i < n; ++i)
            zero += (double) o[(size_t) i] * o[(size_t) i];
        if (zero <= 1.0e-12)
            return;
        for (int lag = 1; lag < (int) acf.size() && lag < n; ++lag)
        {
            double s = 0.0;
            for (int i = lag; i < n; ++i)
                s += (double) o[(size_t) i] * o[(size_t) (i - lag)];
            acf[(size_t) lag] = s / (n - lag) * n;   // Ausgleich für kürzere Überlappung
        }

        // Wertung: Autokorrelation + halbe Doppelperiode, sanfte Vorliebe um 120 BPM
        int bestLag = -1;
        double bestScore = 0.0;
        std::vector<double> score ((size_t) maxLag + 2, 0.0);
        for (int lag = minLag; lag <= maxLag; ++lag)
        {
            const double bpm = 60.0 * onsetRate / lag;
            const double prior = std::exp (-0.5 * std::pow (std::log2 (bpm / 120.0) / 0.9, 2.0));
            const double v = acf[(size_t) lag] + (2 * lag < (int) acf.size() ? 0.5 * acf[(size_t) (2 * lag)] : 0.0);
            score[(size_t) lag] = v * prior;
            if (score[(size_t) lag] > bestScore)
            {
                bestScore = score[(size_t) lag];
                bestLag = lag;
            }
        }
        if (bestLag <= minLag || bestLag >= maxLag)
            return;
        const double a = acf[(size_t) bestLag - 1], b = acf[(size_t) bestLag], c = acf[(size_t) bestLag + 1];
        const double d = a - 2.0 * b + c;
        const double p = std::abs (d) > 1.0e-12 ? juce::jlimit (-0.5, 0.5, 0.5 * (a - c) / d) : 0.0;
        r.bpm = (float) (60.0 * onsetRate / (bestLag + p));
        r.bpmConfidence = (float) juce::jlimit (0.0, 1.0, b / zero);
        if (! std::isfinite (r.bpm))
            r.bpm = r.bpmConfidence = 0.0f;
    }
}
