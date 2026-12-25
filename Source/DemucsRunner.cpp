// Mehrere Abschnitte parallel wie in demucs.cpp/cli-apps/threaded_inference.hpp (MIT, Sevag H), mit Fortschritt
// über alle Threads und Abbruch (der Fortschritts-Rückruf wirft, demucs.cpp ruft ihn laufend auf).
#include "DemucsRunner.h"
#include "model.hpp"
#include <Eigen/Dense>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <thread>
#ifdef _WIN32
 #define NOMINMAX
 #define WIN32_LEAN_AND_MEAN
 #include <windows.h>
#endif

namespace fhdemucs
{
    namespace
    {
        struct Cancelled {};
        constexpr float overlapSeconds = 0.75f;
        constexpr double bytesPerThread = 2.3e9;   // gemessen: ein Demucs-Thread braucht knapp 2 GB

        /** So viele Threads, wie der freie Arbeitsspeicher erlaubt (1,5 GB bleiben frei). */
        int threadsForMemory (int wanted)
        {
           #ifdef _WIN32
            MEMORYSTATUSEX m {};
            m.dwLength = sizeof (m);
            if (GlobalMemoryStatusEx (&m))
            {
                const double avail = (double) m.ullAvailPhys - 1.5e9;
                return std::max (1, std::min (wanted, (int) (avail / bytesPerThread)));
            }
           #endif
            return std::max (1, std::min (wanted, 2));
        }

        bool separateOnce (const std::string& modelFile, const float* left, const float* right, std::int64_t numSamples,
                           int threads, const std::function<bool (float)>& progress, Result& out, std::string& error);
    }

    bool separate (const std::string& modelFile, const float* left, const float* right, std::int64_t numSamples,
                   int threads, const std::function<bool (float)>& progress, Result& out, std::string& error)
    {
        // zu wenig Speicher: mit halb so vielen Threads noch einmal (bis 1)
        for (int t = threadsForMemory (threads); ; t = std::max (1, t / 2))
        {
            error.clear();
            if (separateOnce (modelFile, left, right, numSamples, t, progress, out, error))
                return true;
            if (error != "memory" || t == 1)
                return false;
        }
    }

    namespace
    {
    bool separateOnce (const std::string& modelFile, const float* left, const float* right, std::int64_t numSamples,
                       int threads, const std::function<bool (float)>& progress, Result& out, std::string& error)
    {
        try
        {
            auto model = std::make_unique<demucscpp::demucs_model>();
            if (! demucscpp::load_demucs_model (modelFile, model.get()))
            {
                error = "model";
                return false;
            }
            if (! model->is_4sources)
            {
                error = "model";
                return false;
            }

            const int total = (int) numSamples;
            if (total <= 0) { error = "empty"; return false; }
            // kurze Dateien nicht in zu kleine Stücke teilen (jedes Stück braucht Überlappung)
            threads = std::max (1, std::min (threads, total / (sampleRate * 10) + 1));
            const int overlap = (int) std::floor (sampleRate * overlapSeconds);
            const int segLen = (int) std::ceil ((double) total / threads);

            Eigen::MatrixXf full (2, total);
            for (int i = 0; i < total; ++i) { full (0, i) = left[i]; full (1, i) = right[i]; }

            std::vector<Eigen::MatrixXf> segments;
            for (int t = 0; t < threads; ++t)
            {
                const int start = t * segLen, end = std::min (total, start + segLen);
                Eigen::MatrixXf seg = Eigen::MatrixXf::Zero (2, end - start + 2 * overlap);
                const int before = std::min (overlap, start);
                if (before > 0)
                    seg.block (0, overlap - before, 2, before) = full.block (0, start - before, 2, before);
                const int after = std::min (overlap, total - end);
                if (after > 0)
                    seg.block (0, end - start + overlap, 2, after) = full.block (0, end, 2, after);
                seg.block (0, overlap, 2, end - start) = full.block (0, start, 2, end - start);
                segments.push_back (seg);
            }

            std::vector<std::atomic<float>> prog ((size_t) threads);
            for (auto& p : prog) p = 0.0f;
            std::atomic<bool> cancelled { false };
            std::mutex reportLock;
            auto report = [&]
            {
                float sum = 0.0f;
                for (auto& p : prog) sum += p.load();
                const std::lock_guard<std::mutex> l (reportLock);
                if (! progress (sum / (float) threads))
                    cancelled = true;
            };

            std::vector<Eigen::Tensor3dXf> outs ((size_t) threads);
            std::vector<std::string> errors ((size_t) threads);
            std::vector<std::thread> pool;
            for (int t = 0; t < threads; ++t)
                pool.emplace_back ([&, t]
                {
                   #ifdef _WIN32
                    // niedrige Priorität: die DAW (Audio, Oberfläche) geht immer vor
                    SetThreadPriority (GetCurrentThread(), THREAD_PRIORITY_LOWEST);
                   #endif
                    try
                    {
                        demucscpp::ProgressCallback cb = [&, t] (float p, const std::string&)
                        {
                            prog[(size_t) t] = std::clamp (p, 0.0f, 1.0f);
                            report();
                            if (cancelled.load()) throw Cancelled {};
                        };
                        outs[(size_t) t] = demucscpp::demucs_inference (*model, segments[(size_t) t], cb);
                    }
                    catch (const Cancelled&) { cancelled = true; }
                    catch (const std::bad_alloc&) { errors[(size_t) t] = "memory"; cancelled = true; }
                    catch (const std::exception& e) { errors[(size_t) t] = e.what(); cancelled = true; }
                    catch (...) { errors[(size_t) t] = "unknown"; cancelled = true; }
                });
            for (auto& th : pool) th.join();
            for (auto& e : errors) if (e == "memory") { error = e; return false; }
            for (auto& e : errors) if (! e.empty()) { error = e; return false; }
            if (cancelled.load()) { error = "cancelled"; return false; }

            // Abschnitte mit dreieckiger Gewichtung zusammensetzen
            static const int order[4] { 3, 1, 0, 2 };   // demucs: drums, bass, other, vocals -> Gesang, Bass, Drums, Rest
            for (auto& s : out.stems) for (auto& c : s) c.assign ((size_t) total, 0.0f);
            std::vector<float> weight ((size_t) total, 0.0f);
            const int segFull = segLen + 2 * overlap;
            for (int t = 0; t < threads; ++t)
            {
                const auto& o = outs[(size_t) t];
                const int segStart = t * segLen;
                const int n = (int) o.dimension (2);
                for (int j = 0; j < n && j < segFull; ++j)
                {
                    const int g = segStart + j - overlap;
                    if (g < 0 || g >= total) continue;
                    const float w = (float) std::min (j + 1, segFull - j) / (float) (segFull / 2);
                    weight[(size_t) g] += w;
                    for (int s = 0; s < 4; ++s)
                        for (int c = 0; c < 2; ++c)
                            out.stems[s][c][(size_t) g] += w * o (order[s], c, j);
                }
            }
            for (int s = 0; s < 4; ++s)
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < total; ++i)
                        if (weight[(size_t) i] > 0.0f) out.stems[s][c][(size_t) i] /= weight[(size_t) i];
            progress (1.0f);
            return true;
        }
        catch (const std::bad_alloc&) { error = "memory"; }
        catch (const std::exception& e) { error = e.what(); }
        catch (...) { error = "unknown"; }
        return false;
    }
    }
}
