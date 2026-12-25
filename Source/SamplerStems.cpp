#include "SamplerStems.h"
#include "Stems/ClassicSeparator.h"
#include "DemucsRunner.h"

namespace fhs
{
    StemPtr separateStems (const Source& src, const std::atomic<bool>& cancel, std::atomic<float>& progress)
    {
        const auto len = src.length();
        auto set = std::make_shared<StemSet>();
        set->length = len;
        for (auto& s : set->data)
            for (auto& c : s)
                c.assign ((size_t) len, 0);

        constexpr int block = 4096;
        stems::ClassicSeparator sep;
        sep.prepare (src.sampleRate, block, 2);
        const int latency = sep.getLatency();
        stems::Options opt;

        juce::AudioBuffer<float> in (2, block), del (2, block);
        std::array<juce::AudioBuffer<float>, stems::numStems> out;
        for (auto& o : out) o.setSize (2, block);
        std::array<float* const*, stems::numStems> outPtrs;
        for (int s = 0; s < stems::numStems; ++s) outPtrs[(size_t) s] = out[(size_t) s].getArrayOfWritePointers();

        // Eingang plus "latency" Stille, Ausgang um latency verschoben
        const juce::int64 total = len + latency;
        for (juce::int64 pos = 0; pos < total; pos += block)
        {
            if (cancel.load())
                return {};
            const int n = (int) juce::jmin<juce::int64> (block, total - pos);
            in.clear();
            const int avail = (int) juce::jlimit<juce::int64> (0, n, len - pos);
            for (int c = 0; c < 2 && avail > 0; ++c)
                in.copyFrom (c, 0, src.audio, c, (int) pos, avail);
            sep.process (in.getArrayOfReadPointers(), 2, n, outPtrs.data(), del.getArrayOfWritePointers(), opt);
            for (int i = 0; i < n; ++i)
            {
                const juce::int64 t = pos + i - latency;
                if (t < 0 || t >= len) continue;
                for (int c = 0; c < 2; ++c)
                {
                    const float v[3] { out[stems::vocals].getSample (c, i), out[stems::bass].getSample (c, i), out[stems::drums].getSample (c, i) };
                    for (int s = 0; s < 3; ++s)
                        set->data[(size_t) s][(size_t) c][(size_t) t] = (juce::int16) juce::jlimit (-32767.0f, 32767.0f, std::round (v[s] * StemSet::scale));
                }
            }
            progress = (float) ((double) (pos + n) / (double) total);
        }
        progress = 1.0f;
        return set;
    }

    namespace
    {
        /** Kanal mit hochwertiger Interpolation auf eine andere Rate umrechnen. */
        std::vector<float> resample (const float* in, juce::int64 n, double fromRate, double toRate, juce::int64 outLen)
        {
            std::vector<float> out ((size_t) outLen, 0.0f);
            if (std::abs (fromRate - toRate) < 1.0e-6)
            {
                std::copy (in, in + juce::jmin (n, outLen), out.begin());
                return out;
            }
            juce::WindowedSincInterpolator interp;
            // genug Eingang für die gewünschte Ausgabelänge (am Ende mit Stille aufgefüllt)
            const auto need = (juce::int64) std::ceil (outLen * fromRate / toRate) + 64;
            std::vector<float> src ((size_t) need, 0.0f);
            std::copy (in, in + juce::jmin (n, need), src.begin());
            interp.process (fromRate / toRate, src.data(), out.data(), (int) outLen, (int) need, 0);
            return out;
        }
    }

    bool aiStemsSupported()
    {
        return juce::SystemStats::hasAVX2();
    }

    StemPtr separateStemsAI (const Source& src, const juce::File& modelFile, const std::atomic<bool>& cancel,
                             std::atomic<float>& progress, juce::String& error, int threads)
    {
        if (! aiStemsSupported()) { error = "cpu"; return {}; }
        if (! modelFile.existsAsFile()) { error = "model"; return {}; }
        const auto len = src.length();
        const auto n44 = (juce::int64) std::llround (len * (double) fhdemucs::sampleRate / src.sampleRate);
        auto l = resample (src.audio.getReadPointer (0), len, src.sampleRate, fhdemucs::sampleRate, n44);
        auto r = resample (src.audio.getReadPointer (1), len, src.sampleRate, fhdemucs::sampleRate, n44);
        if (threads <= 0)
            threads = juce::jlimit (1, 16, juce::SystemStats::getNumPhysicalCpus());

        fhdemucs::Result res;
        std::string err;
        const bool ok = fhdemucs::separate (modelFile.getFullPathName().toStdString(), l.data(), r.data(), n44, threads,
                                            [&] (float p) { progress = 0.98f * p; return ! cancel.load(); }, res, err);
        if (! ok)
        {
            error = juce::String (err);
            return {};
        }
        auto set = std::make_shared<StemSet>();
        set->length = len;
        for (int s = 0; s < 3; ++s)
            for (int c = 0; c < 2; ++c)
            {
                auto back = resample (res.stems[s][c].data(), n44, fhdemucs::sampleRate, src.sampleRate, len);
                auto& d = set->data[(size_t) s][(size_t) c];
                d.resize ((size_t) len);
                for (juce::int64 i = 0; i < len; ++i)
                    d[(size_t) i] = (juce::int16) juce::jlimit (-32767.0f, 32767.0f, std::round (back[(size_t) i] * StemSet::scale));
            }
        progress = 1.0f;
        return set;
    }

    SourcePtr mixStems (const Source& src, const StemSet& st, int mask)
    {
        auto mix = std::make_shared<Source>();
        mix->sampleRate = src.sampleRate;
        mix->path = src.path;
        mix->name = src.name;
        const auto len = juce::jmin<juce::int64> (src.length(), st.length);
        mix->audio.setSize (2, (int) src.length());
        mix->audio.clear();
        const bool v = mask & stemVoice, m = mask & stemMelody, b = mask & stemBass, d = mask & stemDrums;
        for (int c = 0; c < 2; ++c)
        {
            const float* x = src.audio.getReadPointer (c);
            float* y = mix->audio.getWritePointer (c);
            for (juce::int64 i = 0; i < len; ++i)
            {
                const float sv = st.get (0, c, i), sb = st.get (1, c, i), sd = st.get (2, c, i);
                const float rest = x[i] - sv - sb - sd;
                y[i] = (v ? sv : 0.0f) + (m ? rest : 0.0f) + (b ? sb : 0.0f) + (d ? sd : 0.0f);
            }
        }
        return mix;
    }

    WaveSummary summariseMix (const Source& mix, const WaveSummary& original)
    {
        WaveSummary w = original;
        const int n = (int) mix.length();
        for (int b = 0; b < w.numBlocks(); ++b)
        {
            const int from = b * WaveSummary::blockSize, to = juce::jmin (n, from + WaveSummary::blockSize);
            float lo = 0.0f, hi = 0.0f;
            for (int i = from; i < to; ++i)
            {
                const float v = 0.5f * (mix.audio.getSample (0, i) + mix.audio.getSample (1, i));
                lo = juce::jmin (lo, v); hi = juce::jmax (hi, v);
            }
            w.lo[(size_t) b] = lo;
            w.hi[(size_t) b] = hi;
        }
        return w;
    }
}
