#include "StemModel.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>

namespace fhs::ai
{
    namespace
    {
        juce::File appData() { return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("Faderhaus"); }
        juce::File testModelDir, testCacheDir;
        std::atomic<bool> autoAiOn { true };

        juce::File overridden (const char* env, const juce::File& fallback)
        {
            if (juce::String (env) == "FH_SAMPLER_MODEL_DIR" && testModelDir != juce::File()) return testModelDir;
            if (juce::String (env) == "FH_SAMPLER_CACHE_DIR" && testCacheDir != juce::File()) return testCacheDir;
            const auto v = juce::SystemStats::getEnvironmentVariable (env, {});
            return v.isNotEmpty() ? juce::File (v) : fallback;
        }
    }

    void setTestDirs (const juce::File& m, const juce::File& c) { testModelDir = m; testCacheDir = c; }
    void setAutoAi (bool b) { autoAiOn = b; }
    bool autoAi()           { return autoAiOn.load(); }

    juce::File modelFile()  { return overridden ("FH_SAMPLER_MODEL_DIR", appData().getChildFile ("Models")).getChildFile (modelName); }
    juce::File cacheDir()   { return overridden ("FH_SAMPLER_CACHE_DIR", appData().getChildFile ("FH Sampler").getChildFile ("Stems")); }

    bool modelInstalled()
    {
        const auto f = modelFile();
        return f.existsAsFile() && f.getSize() == modelBytes;
    }

    juce::String sha256Of (const juce::File& f)
    {
        juce::FileInputStream in (f);
        if (! in.openedOk()) return {};
        return juce::SHA256 (in).toHexString();
    }

    bool downloadModel (std::atomic<float>& progress, const std::atomic<bool>& cancel, juce::String& error, const juce::String& url)
    {
        const auto target = modelFile();
        target.getParentDirectory().createDirectory();
        const auto part = target.withFileExtension (".part");
        part.deleteFile();
        progress = 0.0f;

        std::unique_ptr<juce::InputStream> in;
        if (url.startsWith ("file:"))
            in = juce::URL (url).getLocalFile().createInputStream();
        else
            in = juce::URL (url).createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                                        .withConnectionTimeoutMs (20000).withNumRedirectsToFollow (8));
        if (in == nullptr) { error = "error.download"; return false; }
        {
            juce::FileOutputStream out (part);
            if (! out.openedOk()) { error = "error.download"; return false; }
            juce::HeapBlock<char> buf (1 << 16);
            juce::int64 done = 0;
            for (;;)
            {
                if (cancel.load()) { out.flush(); part.deleteFile(); error = "error.cancelled"; return false; }
                const int n = in->read (buf.get(), 1 << 16);
                if (n <= 0) break;
                out.write (buf.get(), (size_t) n);
                done += n;
                progress = (float) juce::jlimit (0.0, 1.0, (double) done / (double) modelBytes);
            }
            out.flush();
        }
        if (part.getSize() != modelBytes || sha256Of (part) != modelSha256)
        {
            part.deleteFile();
            error = "error.downloadCheck";
            return false;
        }
        target.deleteFile();
        if (! part.moveFileTo (target)) { error = "error.download"; return false; }
        progress = 1.0f;
        return true;
    }

    juce::String cacheKey (const Source& s)
    {
        const juce::File f (s.path);
        if (s.path.isEmpty() || ! f.existsAsFile())
            return {};
        const auto id = s.path + "|" + juce::String (f.getSize()) + "|" + juce::String (f.getLastModificationTime().toMilliseconds())
                      + "|" + juce::String (s.length()) + "|htdemucs-4s-v1";
        return juce::SHA256 (id.toUTF8()).toHexString().substring (0, 32);
    }

    StemPtr loadCache (const juce::String& key, const Source& src)
    {
        if (key.isEmpty()) return {};
        auto f = cacheDir().getChildFile (key + ".flac");
        if (! f.existsAsFile()) return {};
        juce::FlacAudioFormat flac;
        std::unique_ptr<juce::AudioFormatReader> r (flac.createReaderFor (f.createInputStream().release(), true));
        if (r == nullptr || r->numChannels != 6 || r->lengthInSamples != src.length()) return {};
        juce::AudioBuffer<float> b (6, (int) r->lengthInSamples);
        r->read (&b, 0, b.getNumSamples(), 0, true, true);
        auto set = std::make_shared<StemSet>();
        set->length = src.length();
        for (int s = 0; s < 3; ++s)
            for (int c = 0; c < 2; ++c)
            {
                auto& d = set->data[(size_t) s][(size_t) c];
                d.resize ((size_t) set->length);
                const float* x = b.getReadPointer (s * 2 + c);
                for (juce::int64 i = 0; i < set->length; ++i)   // im Cache halbiert (Spielraum bis +-2)
                    d[(size_t) i] = (juce::int16) juce::jlimit (-32767.0f, 32767.0f, std::round (x[i] * 2.0f * StemSet::scale));
            }
        f.setLastModificationTime (juce::Time::getCurrentTime());   // zuletzt benutzt (für das Aufräumen)
        return set;
    }

    void saveCache (const juce::String& key, const StemSet& st, double sampleRate)
    {
        if (key.isEmpty()) return;
        auto dir = cacheDir();
        dir.createDirectory();
        auto f = dir.getChildFile (key + ".flac");
        auto tmp = f.withFileExtension (".tmp");
        tmp.deleteFile();
        {
            juce::AudioBuffer<float> b (6, (int) st.length);
            for (int s = 0; s < 3; ++s)
                for (int c = 0; c < 2; ++c)
                {
                    float* y = b.getWritePointer (s * 2 + c);
                    for (juce::int64 i = 0; i < st.length; ++i)
                        y[i] = st.get (s, c, i) * 0.5f;
                }
            std::unique_ptr<juce::OutputStream> out (tmp.createOutputStream());
            if (out == nullptr) return;
            juce::FlacAudioFormat flac;
            auto w = flac.createWriterFor (out, juce::AudioFormatWriterOptions().withSampleRate (sampleRate).withNumChannels (6).withBitsPerSample (24));
            if (w == nullptr) { tmp.deleteFile(); return; }
            w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
        }
        f.deleteFile();
        tmp.moveFileTo (f);
        trimCache();
    }

    void trimCache (juce::int64 maxBytes)
    {
        auto files = cacheDir().findChildFiles (juce::File::findFiles, false, "*.flac");
        std::sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b)
                   { return a.getLastModificationTime() > b.getLastModificationTime(); });
        juce::int64 total = 0;
        for (auto& f : files)
        {
            total += f.getSize();
            if (total > maxBytes)
                f.deleteFile();   // eigener Zwischenspeicher, jederzeit neu berechenbar
        }
    }
}
