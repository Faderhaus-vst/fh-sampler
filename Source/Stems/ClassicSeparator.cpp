// Gemeinsame Quellentrennung für FH Rebalance und PB Stem EQ (siehe ClassicSeparator.h).
// Kopie aus FH Rebalance (PB Rebalance/Source/Stems), unverändert - für FH Sampler (Stems beim Laden, offline).
#include "ClassicSeparator.h"
#include <algorithm>
#include <cmath>

using namespace juce;

namespace stems
{
    int ClassicSeparator::fftSizeFor (double sr)
    {
        return sr <= 50000.0 ? 2048 : sr <= 100000.0 ? 4096 : 8192;
    }

    void ClassicSeparator::prepare (double newSampleRate, int, int numChannels)
    {
        sampleRate = newSampleRate;
        channels = jlimit (1, 2, numChannels);
        fftSize = fftSizeFor (sampleRate);
        hop = fftSize / overlap;
        bins = fftSize / 2 + 1;
        latency = fftSize - 1 + lookFrames * hop;
        fft = std::make_unique<dsp::FFT> (roundToInt (std::log2 ((double) fftSize)));

        // periodisches Hann für Analyse und Synthese; die Summe der w² über die Rahmen ist konstant
        window.resize ((size_t) fftSize);
        double sumSquares = 0.0;
        for (int n = 0; n < fftSize; ++n)
        {
            window[(size_t) n] = (float) (0.5 - 0.5 * std::cos (MathConstants<double>::twoPi * n / fftSize));
            sumSquares += (double) window[(size_t) n] * window[(size_t) n];
        }

        work.assign ((size_t) fftSize * 2, 0.0f);
        // Skalierung des Rückwegs messen statt annehmen
        work[5] = 1.0f;
        fft->performRealOnlyForwardTransform (work.data(), true);
        fft->performRealOnlyInverseTransform (work.data());
        olaScale = (float) (1.0 / ((double) work[5] * sumSquares / hop));

        ringSize = (int) nextPowerOfTwo (latency + fftSize + 1);
        ringMask = ringSize - 1;
        for (auto& r : inRing)
            r.assign ((size_t) ringSize, 0.0f);
        for (auto& s : accum)
            for (auto& r : s)
                r.assign ((size_t) ringSize, 0.0f);
        for (auto& s : spec)
            for (auto& c : s)
                c.assign ((size_t) bins * 2, 0.0f);
        for (auto& m : mag)
            m.assign ((size_t) bins, 0.0f);

        for (auto* v : { &harm, &perc, &centre, &binHz, &lowW, &bandW, &comb, &hc, &whitened })
            v->assign ((size_t) bins, 0.0f);
        scratch.assign ((size_t) (2 * freqMedianHalf + 1 + slots + 4), 0.0f);
        for (auto& m : mask)
            m.assign ((size_t) bins, 0.0f);
        for (auto& m : maskSmooth)
            m.assign ((size_t) bins, 0.0f);

        for (int k = 0; k < bins; ++k)
        {
            const float hz = (float) (k * sampleRate / fftSize);
            binHz[(size_t) k] = hz;
            // Stimmbereich: weicher Hochpass bei 100 Hz, weicher Tiefpass bei 10 kHz (je 4. Ordnung)
            const float hp = hz <= 0.0f ? 0.0f : 1.0f / (1.0f + std::pow (100.0f / hz, 4.0f));
            const float lp = 1.0f / (1.0f + std::pow (hz / 10000.0f, 4.0f));
            bandW[(size_t) k] = hp * lp;
        }

        reset();
    }

    void ClassicSeparator::reset()
    {
        for (auto& r : inRing)
            std::fill (r.begin(), r.end(), 0.0f);
        for (auto& s : accum)
            for (auto& r : s)
                std::fill (r.begin(), r.end(), 0.0f);
        for (auto& s : spec)
            for (auto& c : s)
                std::fill (c.begin(), c.end(), 0.0f);
        for (auto& m : mag)
            std::fill (m.begin(), m.end(), 0.0f);
        now = 0;
        sinceFrame = 0;
        framesDone = 0;
        confSmooth = 0.0f;
        masksFresh = true;
        pitchHz = 0.0f;
        pitchConfidence = 0.0f;
    }

    void ClassicSeparator::process (const float* const* input, int numChannels, int numSamples,
                                    float* const* const* stemOut, float* const* delayedOut, const Options& options)
    {
        ScopedNoDenormals noDenormals;
        const int outChannels = jlimit (1, channels, numChannels);

        for (int i = 0; i < numSamples; ++i)
        {
            const int w = (int) (now & ringMask);
            for (int ch = 0; ch < channels; ++ch)
                inRing[(size_t) ch][(size_t) w] = input[jmin (ch, numChannels - 1)][i];

            if (++sinceFrame == hop)
            {
                sinceFrame = 0;
                runFrame (options);   // Rahmen endet beim eben geschriebenen Sample
            }

            const int r = (int) ((now - latency) & ringMask);
            for (int ch = 0; ch < outChannels; ++ch)
            {
                const float d = inRing[(size_t) ch][(size_t) r];
                float sum = 0.0f;
                for (int s = 0; s < 3; ++s)
                {
                    auto& a = accum[(size_t) s][(size_t) ch][(size_t) r];
                    stemOut[s][ch][i] = a;
                    sum += a;
                    a = 0.0f;
                }
                stemOut[rest][ch][i] = d - sum;
                delayedOut[ch][i] = d;
            }
            // Mono-Eingang in Stereo-Vorbereitung: zweiter Kanal-Akkumulator trotzdem leeren
            for (int ch = outChannels; ch < channels; ++ch)
                for (int s = 0; s < 3; ++s)
                    accum[(size_t) s][(size_t) ch][(size_t) r] = 0.0f;

            ++now;
        }
    }

    void ClassicSeparator::runFrame (const Options& options)
    {
        const int slot = (int) (framesDone % slots);
        const long long start = now - fftSize + 1;

        for (int ch = 0; ch < channels; ++ch)
        {
            const auto& ring = inRing[(size_t) ch];
            for (int n = 0; n < fftSize; ++n)
                work[(size_t) n] = ring[(size_t) ((start + n) & ringMask)] * window[(size_t) n];
            std::fill (work.begin() + fftSize, work.end(), 0.0f);
            fft->performRealOnlyForwardTransform (work.data(), true);
            std::copy (work.begin(), work.begin() + 2 * bins, spec[(size_t) slot][(size_t) ch].begin());
        }

        auto& m = mag[(size_t) slot];
        const auto& sl = spec[(size_t) slot][0];
        const auto& sr = spec[(size_t) slot][(size_t) (channels > 1 ? 1 : 0)];
        for (int k = 0; k < bins; ++k)
        {
            const float pl = sl[(size_t) (2 * k)] * sl[(size_t) (2 * k)] + sl[(size_t) (2 * k + 1)] * sl[(size_t) (2 * k + 1)];
            const float pr = sr[(size_t) (2 * k)] * sr[(size_t) (2 * k)] + sr[(size_t) (2 * k + 1)] * sr[(size_t) (2 * k + 1)];
            m[(size_t) k] = std::sqrt (pl + pr);
        }

        ++framesDone;
        if (framesDone <= lookFrames)
            return;

        const int centreSlot = (int) ((framesDone - 1 - lookFrames) % slots);
        computeMasks (centreSlot, options);

        // Gesang, Bass, Drums zurück in den Zeitbereich; Rahmen der Mitte endet lookFrames Sprünge früher
        const long long outStart = now - (long long) lookFrames * hop - fftSize + 1;
        for (int s = 0; s < 3; ++s)
        {
            const auto& msk = maskSmooth[(size_t) s];
            for (int ch = 0; ch < channels; ++ch)
            {
                const auto& x = spec[(size_t) centreSlot][(size_t) ch];
                for (int k = 0; k < bins; ++k)
                {
                    work[(size_t) (2 * k)] = x[(size_t) (2 * k)] * msk[(size_t) k];
                    work[(size_t) (2 * k + 1)] = x[(size_t) (2 * k + 1)] * msk[(size_t) k];
                }
                std::fill (work.begin() + 2 * bins, work.end(), 0.0f);
                fft->performRealOnlyInverseTransform (work.data());
                auto& a = accum[(size_t) s][(size_t) ch];
                for (int n = 0; n < fftSize; ++n)
                    a[(size_t) ((outStart + n) & ringMask)] += work[(size_t) n] * window[(size_t) n] * olaScale;
            }
        }
    }

    void ClassicSeparator::computeMasks (int c, const Options& options)
    {
        constexpr float eps = 1.0e-12f;
        const auto& mc = mag[(size_t) c];

        // 1. HPSS, angepasst an fertige Mixe:
        //    hoch: gehaltener Pegel = Zeit-Median über ±4 Rahmen, je Rahmen das Maximum aus ±1 Bin (Vibrato
        //          verschmiert Obertöne sonst über die Zeit und zählt als Anschlag). Perkussiv = das Kleinere aus
        //          Frequenz-Median (breitbandig) und Überschuss über den gehaltenen Pegel (neu) - ein dichter
        //          gehaltener Akkord ist zwar breit, aber nicht neu.
        //    tief: gehaltener Pegel = Minimum über ±4 Rahmen, perkussiv = Überschuss darüber. Eine Kick ist schmal
        //          und klingt 50 ms und länger, der Frequenz-Median sieht sie nicht; sie ist aber neu.
        //    Übergang bei ca. 300 Hz (weich).
        for (int k = 0; k < bins; ++k)
        {
            const int k0 = jmax (0, k - 1), k1 = jmin (bins - 1, k + 1);
            float lowest = 1.0e30f;
            for (int j = 0; j < slots; ++j)
            {
                const auto& mj = mag[(size_t) j];
                scratch[(size_t) j] = jmax (mj[(size_t) k0], mj[(size_t) k], mj[(size_t) k1]);
                lowest = jmin (lowest, mj[(size_t) k]);
            }
            std::nth_element (scratch.begin(), scratch.begin() + slots / 2, scratch.begin() + slots);
            const float heldHigh = scratch[(size_t) (slots / 2)];

            const int lo = jmax (0, k - freqMedianHalf), hi = jmin (bins - 1, k + freqMedianHalf);
            const int count = hi - lo + 1;
            for (int j = 0; j < count; ++j)
                scratch[(size_t) j] = mc[(size_t) (lo + j)];
            std::nth_element (scratch.begin(), scratch.begin() + count / 2, scratch.begin() + count);
            const float freqMedian = scratch[(size_t) (count / 2)];

            const float x = mc[(size_t) k];
            const float percHigh = jmin (freqMedian, jmax (0.0f, x - heldHigh));
            const float percLow = jmax (0.0f, x - lowest);

            const float r = binHz[(size_t) k] / 300.0f, r2 = r * r;
            const float wl = 1.0f / (1.0f + r2 * r2);
            harm[(size_t) k] = wl * lowest + (1.0f - wl) * heldHigh;
            perc[(size_t) k] = wl * percLow + (1.0f - wl) * percHigh;
        }

        // 2. Mitte: 2·Re(L·R*) / (|L|² + |R|²), gleiche Phase und gleicher Pegel = 1
        const auto& xl = spec[(size_t) c][0];
        const auto& xr = spec[(size_t) c][(size_t) (channels > 1 ? 1 : 0)];
        for (int k = 0; k < bins; ++k)
        {
            const float lr = xl[(size_t) (2 * k)], li = xl[(size_t) (2 * k + 1)];
            const float rr = xr[(size_t) (2 * k)], ri = xr[(size_t) (2 * k + 1)];
            const float cross = lr * rr + li * ri;
            const float power = lr * lr + li * li + rr * rr + ri * ri;
            const float psi = jlimit (0.0f, 1.0f, 2.0f * cross / (power + eps));
            const float p2 = psi * psi;
            centre[(size_t) k] = p2 * p2 * p2;   // psi^6: ab ca. 20° aus der Mitte deutlich weniger
        }

        // Bass-Grenze: weicher Tiefpass 4. Ordnung
        const float bassHz = jlimit (40.0f, 500.0f, options.bassHz);
        for (int k = 0; k < bins; ++k)
        {
            const float r = binHz[(size_t) k] / bassHz;
            const float r2 = r * r;
            lowW[(size_t) k] = 1.0f / (1.0f + r2 * r2);
        }

        // harmonischer, mittiger Anteil im Stimmbereich -> Grundton
        for (int k = 0; k < bins; ++k)
        {
            const float h2 = harm[(size_t) k] * harm[(size_t) k], p2 = perc[(size_t) k] * perc[(size_t) k];
            const float mh = h2 / (h2 + p2 + eps);
            hc[(size_t) k] = mh * mc[(size_t) k] * centre[(size_t) k] * bandW[(size_t) k] * (1.0f - lowW[(size_t) k]);
        }
        float confidence = 0.0f;
        const float f0 = estimatePitch (hc.data(), confidence);
        confSmooth = 0.6f * confSmooth + 0.4f * confidence;
        pitchHz.store (confSmooth > 0.15f ? f0 : 0.0f, std::memory_order_relaxed);
        pitchConfidence.store (confSmooth, std::memory_order_relaxed);

        // 3. Rohgewichte (Zerlegung, Summe 1) und Schärfe
        const float binWidth = (float) (sampleRate / fftSize);
        const float combAmount = 0.5f * confSmooth;
        const float e = 0.6f + 2.4f * jlimit (0.0f, 1.0f, options.sharpness);
        for (int k = 0; k < bins; ++k)
        {
            const float hz = binHz[(size_t) k];
            const float h2 = harm[(size_t) k] * harm[(size_t) k], p2 = perc[(size_t) k] * perc[(size_t) k];
            const float mh = (h2 + 0.5f * eps) / (h2 + p2 + eps);   // Stille: halb/halb
            const float mp = 1.0f - mh;

            // Grundton-Kamm: Nähe zum nächsten Oberton (Breite wächst mit der Ordnung)
            float pw = 1.0f;
            if (f0 > 0.0f && hz < 6000.0f)
            {
                const float h = jmax (1.0f, std::round (hz / f0));
                const float sigma = jmax (0.7f * binWidth, 0.025f * h * f0);
                const float d = (hz - h * f0) / sigma;
                const float cw = std::exp (-0.5f * d * d);
                pw = 1.0f - combAmount + combAmount * cw;
            }
            comb[(size_t) k] = pw;

            const float v = centre[(size_t) k] * bandW[(size_t) k] * pw;
            float w[numStems];
            w[drums] = mp;
            w[bass] = mh * lowW[(size_t) k];
            w[vocals] = mh * (1.0f - lowW[(size_t) k]) * v;
            w[rest] = mh * (1.0f - lowW[(size_t) k]) * (1.0f - v);

            float sum = 0.0f;
            for (int s = 0; s < numStems; ++s)
            {
                w[s] = std::pow (jmax (0.0f, w[s]), e);
                sum += w[s];
            }
            const float inv = sum > 0.0f ? 1.0f / sum : 0.0f;
            for (int s = 0; s < numStems; ++s)
                mask[(size_t) s][(size_t) k] = sum > 0.0f ? w[s] * inv : (s == rest ? 1.0f : 0.0f);
        }

        // 4. Glättung: über die Frequenz (1/4, 1/2, 1/4), dann über die Zeit (Einpol) - beides linear, Summe bleibt 1
        const float keep = masksFresh ? 0.0f : 0.45f;
        for (int s = 0; s < numStems; ++s)
        {
            const auto& raw = mask[(size_t) s];
            auto& out = maskSmooth[(size_t) s];
            for (int k = 0; k < bins; ++k)
            {
                const float l = raw[(size_t) jmax (0, k - 1)], r = raw[(size_t) jmin (bins - 1, k + 1)];
                const float f = 0.25f * l + 0.5f * raw[(size_t) k] + 0.25f * r;
                out[(size_t) k] = keep * out[(size_t) k] + (1.0f - keep) * f;
            }
        }
        masksFresh = false;
    }

    float ClassicSeparator::estimatePitch (const float* h, float& confidence)
    {
        confidence = 0.0f;
        const float binWidth = (float) (sampleRate / fftSize);

        // aufhellen: Abstand zum örtlichen Mittel (±6 Bins), damit Rauschen zwischen den Obertönen nicht zählt
        constexpr int half = 6;
        float run = 0.0f;
        int count = 0;
        for (int k = 0; k <= jmin (half, bins - 1); ++k) { run += h[k]; ++count; }
        for (int k = 0; k < bins; ++k)
        {
            whitened[(size_t) k] = jmax (0.0f, h[k] - run / (float) count);
            const int add = k + half + 1, sub = k - half;
            if (add < bins) { run += h[add]; ++count; }
            if (sub >= 0)   { run -= h[sub]; --count; }
        }

        const auto peakAt = [&] (float pos)
        {
            const int k = (int) std::round (pos);
            if (k < 1 || k >= bins - 1)
                return 0.0f;
            return jmax (whitened[(size_t) (k - 1)], whitened[(size_t) k], whitened[(size_t) (k + 1)]);
        };

        constexpr int candidates = 120;
        constexpr float minHz = 80.0f, maxHz = 1000.0f, maxHarmonicHz = 5000.0f;
        float best = 0.0f, bestHz = 0.0f;
        for (int j = 0; j < candidates; ++j)
        {
            const float f0 = minHz * std::pow (maxHz / minHz, (float) j / (float) (candidates - 1));
            float sal = 0.0f, weight = 1.0f;
            for (int harmonic = 1; harmonic <= 12 && harmonic * f0 < maxHarmonicHz; ++harmonic)
            {
                sal += weight * peakAt (harmonic * f0 / binWidth);
                weight *= 0.85f;
            }
            if (sal > best)
            {
                best = sal;
                bestHz = f0;
            }
        }
        if (bestHz <= 0.0f)
            return 0.0f;

        // Sicherheit: Anteil der Energie auf dem Kamm gegenüber dem, was ein zufälliges Spektrum dort hätte
        double onComb = 0.0, total = 0.0, coverage = 0.0;
        int used = 0;
        for (int k = 1; k < bins; ++k)
        {
            const float hz = k * binWidth;
            if (hz < 120.0f || hz > maxHarmonicHz)
                continue;
            const float harmonic = jmax (1.0f, std::round (hz / bestHz));
            const float sigma = jmax (0.7f * binWidth, 0.025f * harmonic * bestHz);
            const float d = (hz - harmonic * bestHz) / sigma;
            const float cw = std::exp (-0.5f * d * d);
            const double e = (double) h[k] * h[k];
            onComb += e * cw;
            total += e;
            coverage += cw;
            ++used;
        }
        if (total <= 1.0e-12 || used == 0)
            return 0.0f;
        const double rho = coverage / used;
        const double frac = onComb / total;
        confidence = (float) jlimit (0.0, 1.0, 1.5 * (frac - rho) / jmax (1.0e-6, 1.0 - rho));
        return bestHz;
    }
}
