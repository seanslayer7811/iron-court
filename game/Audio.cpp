// Iron Court - audio (C++ port of Audio.cs / Backgrounds.cs). See Audio.h.
#define NOMINMAX
#include "Audio.h"

#define STB_VORBIS_HEADER_ONLY
#include "third_party/stb_vorbis.c"
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "third_party/miniaudio.h"
#undef STB_VORBIS_HEADER_ONLY
#include "third_party/stb_vorbis.c"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>

namespace fs = std::filesystem;

namespace ic {

static constexpr float Pi = 3.14159265358979f;
static constexpr int Rate = AudioEngine::Rate;

// ============================================================================ mixer
std::atomic<float> AudioEngine::listenerX{ 0.0f };
std::atomic<float> AudioEngine::masterVolume{ 0.9f };
std::atomic<float> AudioEngine::effectsVolume{ 1.8f };
std::atomic<float> AudioEngine::ambienceVolume{ 0.6f };

namespace {
    constexpr float ListenerDepth = 4.0f;   // metres in front of the fight plane
    constexpr float RefDist = 4.0f;

    struct Voice {
        int id = 0;
        BufPtr data, dataR;   // dataR set = stereo bed
        double pos = 0;
        float rate = 1, gain = 1;
        bool spatial = false;
        float x = 0, z = 0, fixedPan = 0;
        bool loop = false, ambience = false, stopWhenSilent = false;
        float send = 0;
        float fadeGain = 1, fadeTarget = 1, fadeStep = 0;
        // physical rendering state
        float y = 1;
        float delay = -1;                 // current propagation delay, samples (-1 = not started)
        float airLp = 0, reflLp = 0;
        float panL = -1, panR = 0;        // stereo pan gains (-1 = not started)
    };

    constexpr float EarHeight = 1.6f;     // camera / listener height
    Hrtf hrtf;
    Air air;
    AcousticSpace space;
    RoomIR room;
    struct RoomConv { Convolver l, r; };
    RoomConv* conv = nullptr;                          // audio thread
    std::atomic<RoomConv*> pendingConv{ nullptr };
    std::atomic<RoomConv*> retiredConv{ nullptr };
    float airCutoff[401];                              // per 0.5 m of distance
    std::atomic<bool> airReady{ false };
    std::vector<float> scratch, revL, revR;

    float AirCut(float r) { if (!airReady) return 20000; int i = std::clamp((int)(r * 2), 0, 400); return airCutoff[i]; }

    enum class CmdType { Play, Stop, Fade, FadeEffects };
    constexpr size_t MaxVoices = 96;                   // more than this at once and the oldest effects fade out
    std::atomic<int> activeVoices{ 0 }, peakVoices{ 0 }, stolenVoices{ 0 };
    std::atomic<float> minLimiter{ 1.0f };
    struct Cmd { CmdType type; Voice voice; int id; float target, seconds; };

    std::mutex cmdLock;
    std::vector<Cmd> pending;
    std::vector<Voice> voices;          // audio thread only
    std::atomic<int> nextId{ 1 };
    ma_device device;
    bool started = false;
    float limGain = 1.0f;
    std::vector<float> dry, wetIn;

    // Freeverb-style stereo reverb: 8 combs + 4 allpasses per channel.
    struct Comb {
        std::vector<float> buf; size_t idx = 0; float fb, damp, store = 0;
        Comb(int n, float fb_, float damp_) : buf(n), fb(fb_), damp(damp_) {}
        float Run(float x) { float y = buf[idx]; store = y * (1 - damp) + store * damp; buf[idx] = x + store * fb; if (++idx >= buf.size()) idx = 0; return y; }
    };
    struct AllPass {
        std::vector<float> buf; size_t idx = 0;
        explicit AllPass(int n) : buf(n) {}
        float Run(float x) { float b = buf[idx]; float y = -x + b; buf[idx] = x + b * 0.5f; if (++idx >= buf.size()) idx = 0; return y; }
    };
    struct Reverb {
        std::vector<Comb> cl, cr; std::vector<AllPass> al, ar;
        Reverb() {
            const int combs[] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
            const int alls[] = { 556, 441, 341, 225 };
            float scale = Rate / 44100.0f;
            for (int c : combs) { cl.emplace_back((int)(c * scale), 0.84f, 0.42f); cr.emplace_back((int)((c + 23) * scale), 0.84f, 0.42f); }
            for (int a : alls) { al.emplace_back((int)(a * scale)); ar.emplace_back((int)((a + 23) * scale)); }
        }
        void Process(float input, float& l, float& r) {
            float x = input * 0.08f; l = 0; r = 0;
            for (size_t i = 0; i < cl.size(); i++) { l += cl[i].Run(x); r += cr[i].Run(x); }
            for (size_t i = 0; i < al.size(); i++) { l = al[i].Run(l); r = ar[i].Run(r); }
        }
    };
    Reverb* reverb = nullptr;

    inline float At(const Buf& d, long long i, bool loop) {
        long long len = (long long)d.size();
        if (i < 0) return loop ? d[(size_t)(i + len)] : 0.0f;
        if (i >= len) return loop ? d[(size_t)(i - len)] : 0.0f;
        return d[(size_t)i];
    }

    // 4-point Hermite interpolation: clean pitch variation without dulling or aliasing grit.
    inline float Sample(const Buf& d, double pos, bool loop) {
        long long len = (long long)d.size();
        if (len == 0) return 0;
        if (pos < 0) { if (!loop) return 0; pos += (double)len; }
        long long i1 = (long long)pos;
        float t = (float)(pos - (double)i1);
        if (i1 >= len) { if (!loop) return 0; i1 %= len; }
        float xm1 = At(d, i1 - 1, loop), x0 = d[(size_t)i1], x1 = At(d, i1 + 1, loop), x2 = At(d, i1 + 2, loop);
        float c1 = 0.5f * (x1 - xm1);
        float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
        float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * t + c2) * t + c1) * t + x0;
    }

    inline float SoftClip(float x) {
        if (x > 3) return 1;
        if (x < -3) return -1;
        return x * (27 + x * x) / (27 + 9 * x * x);
    }

    void Mix(float* out, int frames) {
        {
            std::unique_lock<std::mutex> lk(cmdLock, std::try_to_lock);
            if (lk.owns_lock()) {
                for (auto& c : pending) {
                    if (c.type == CmdType::Play) voices.push_back(c.voice);
                    else if (c.type == CmdType::Stop) {   // stopped with a 5 ms fade: no click
                        for (auto& v : voices) if (v.id == c.id) { v.fadeTarget = 0; v.fadeStep = std::max(v.fadeGain, 0.001f) / (0.005f * Rate); v.stopWhenSilent = true; }
                    }
                    else if (c.type == CmdType::FadeEffects) {   // a scene change: every effect still sounding fades away (ambience stays)
                        for (auto& v : voices) if (!v.ambience && !v.dataR) { v.fadeTarget = 0; v.fadeStep = std::max(v.fadeGain, 0.001f) / std::max(1.0f, c.seconds * Rate); v.stopWhenSilent = true; }
                    }
                    else for (auto& v : voices) if (v.id == c.id) {
                        v.fadeTarget = c.target;
                        v.fadeStep = std::fabs(c.target - v.fadeGain) / std::max(1.0f, c.seconds * Rate);
                        v.stopWhenSilent = c.target <= 0;
                    }
                }
                pending.clear();
                // too many voices: the oldest one-shot effects fade out over 5 ms (never the ambience or a loop)
                size_t live = 0; for (auto& v : voices) if (!v.stopWhenSilent) live++;
                for (size_t i = 0; i < voices.size() && live > MaxVoices; i++) {
                    Voice& v = voices[i];
                    if (v.loop || v.ambience || v.dataR || v.stopWhenSilent) continue;
                    v.fadeTarget = 0; v.fadeStep = std::max(v.fadeGain, 0.001f) / (0.005f * Rate); v.stopWhenSilent = true; live--; stolenVoices++;
                }
            }
        }
        if ((int)dry.size() < frames * 2) { dry.resize(frames * 2); wetIn.resize(frames); }
        std::fill(dry.begin(), dry.begin() + frames * 2, 0.0f);
        std::fill(wetIn.begin(), wetIn.begin() + frames, 0.0f);
        float lx = AudioEngine::listenerX.load();
        float fxVol = AudioEngine::effectsVolume.load(), ambVol = AudioEngine::ambienceVolume.load();

        for (int vi = (int)voices.size() - 1; vi >= 0; vi--) {
            Voice& v = voices[vi];
            const Buf& data = *v.data;
            long long len = (long long)data.size();
            bool finished = false;
            auto stepFade = [&v]() {
                if (v.fadeGain != v.fadeTarget) {
                    if (v.fadeGain < v.fadeTarget) v.fadeGain = std::min(v.fadeTarget, v.fadeGain + v.fadeStep);
                    else v.fadeGain = std::max(v.fadeTarget, v.fadeGain - v.fadeStep);
                }
            };
            if (v.dataR) {
                // stereo bed: both channels straight through
                const Buf& dr = *v.dataR;
                float sg = v.gain * (v.ambience ? ambVol : fxVol) * 0.75f;
                for (int i = 0; i < frames; i++) {
                    stepFade();
                    float l = Sample(data, v.pos, v.loop), r = Sample(dr, v.pos, v.loop);
                    dry[i * 2] += l * sg * v.fadeGain;
                    dry[i * 2 + 1] += r * sg * v.fadeGain;
                    if (v.send > 0) wetIn[i] += (l + r) * 0.5f * sg * v.send * v.fadeGain;
                    v.pos += 1;
                    if (v.pos >= len) { if (v.loop) v.pos -= len; else { finished = true; break; } }
                }
            } else if (v.spatial) {
                // ---- physical rendering: delay, spreading, air, floor reflection, then plain stereo panning ----
                float dx = v.x - lx, dz = v.z + ListenerDepth, dy = v.y - EarHeight;
                float dh = std::sqrt(dx * dx + dz * dz);
                float r = std::max(0.3f, std::sqrt(dh * dh + dy * dy));
                float rRefl = std::sqrt(dh * dh + (EarHeight + v.y) * (EarHeight + v.y));
                // left/right only: constant-power pan from the source's sideways angle (no head filtering)
                float pan = std::clamp(dx / std::max(dh, 0.3f), -1.0f, 1.0f);
                float angle = (pan + 1) * Pi / 4;
                float tL = std::cos(angle) * 1.336f, tR = std::sin(angle) * 1.336f;   // centre level matches the old HRTF mix (0.945 per ear)
                if (v.panL < 0) { v.panL = tL; v.panR = tR; }
                float pL0 = v.panL, pR0 = v.panR;
                float c = air.SpeedOfSound();
                float target = r / c * Rate;
                if (v.delay < 0) v.delay = target;
                float dStep = (target - v.delay) / frames;           // moving sources: Doppler
                float reflExtra = (rRefl - r) / c * Rate;
                float gD = RefDist / std::max(r, 1.0f);               // 1/r spreading
                float spread = r / rRefl;
                const Material& fm = std::fabs(v.z) < 3 ? MaterialFor(Stage::SurfaceAt((int)(v.x * 1000))) : *space.floor;
                float gLow = std::sqrt(1 - (fm.absorb[0] + fm.absorb[1] + fm.absorb[2]) / 3), gHigh = std::sqrt(1 - (fm.absorb[4] + fm.absorb[5] + fm.absorb[6]) / 3);
                float aAir = 1.0f - std::exp(-2.0f * Pi * std::min(20000.0f, AirCut(r)) / Rate);
                static const float aRefl = 1.0f - std::exp(-2.0f * Pi * 1000.0f / Rate);
                float vg = v.gain * (v.ambience ? ambVol : fxVol);
                float sendG = vg * std::min(1.0f, 12.0f / r);
                float invF = 1.0f / frames;
                for (int i = 0; i < frames; i++) {
                    stepFade();
                    v.delay += dStep;
                    double p = v.pos - v.delay;
                    float sD = Sample(data, p, v.loop);
                    float sR = Sample(data, p - reflExtra, v.loop);
                    v.airLp += aAir * (sD - v.airLp);
                    v.reflLp += aRefl * (sR - v.reflLp);
                    float refl = (gHigh * sR + (gLow - gHigh) * v.reflLp) * spread;
                    float s = (v.airLp + refl) * vg * gD * v.fadeGain;
                    float t = (i + 1) * invF;   // glide the pan across the block: no zipper noise as fighters move
                    dry[i * 2] += s * (pL0 + (tL - pL0) * t);
                    dry[i * 2 + 1] += s * (pR0 + (tR - pR0) * t);
                    wetIn[i] += sD * sendG * v.fadeGain;
                    v.pos += v.rate;
                    if (v.loop) { if (v.pos >= len) v.pos -= len; }
                    else if (v.pos - v.delay - reflExtra >= len) { finished = true; break; }
                }
                v.panL = tL; v.panR = tR;
            } else {
                // non-positional sounds (menus): plain constant-power pan
                float angle = (v.fixedPan + 1) * Pi / 4;
                float vg = v.gain * (v.ambience ? ambVol : fxVol);
                float gl = std::cos(angle) * vg, gr = std::sin(angle) * vg;
                for (int i = 0; i < frames; i++) {
                    stepFade();
                    float s = Sample(data, v.pos, v.loop);
                    dry[i * 2] += s * gl * v.fadeGain;
                    dry[i * 2 + 1] += s * gr * v.fadeGain;
                    wetIn[i] += s * vg * v.send * v.fadeGain;
                    v.pos += v.rate;
                    if (v.pos >= len) { if (v.loop) v.pos -= len; else { finished = true; break; } }
                }
            }
            if (finished || (v.stopWhenSilent && v.fadeGain <= 0)) voices.erase(voices.begin() + vi);
        }

        // Peak limiter: lets the effects run hot without harsh clipping.
        const float threshold = 0.92f;
        static const float attack = 1.0f - std::exp(-1.0f / (0.0002f * Rate));
        static const float release = 1.0f - std::exp(-1.0f / (0.25f * Rate));   // slow enough not to pump on loud gore
        float master = AudioEngine::masterVolume.load();
        if (RoomConv* nc = pendingConv.exchange(nullptr)) {   // stage changed: switch reverbs (the old one is freed on the game thread)
            RoomConv* old = conv; conv = nc;
            if (old) delete retiredConv.exchange(old);
        }
        if ((int)revL.size() < frames) { revL.resize(frames); revR.resize(frames); }
        if (conv) { conv->l.Process(wetIn.data(), revL.data(), frames); conv->r.Process(wetIn.data(), revR.data(), frames); }
        for (int i = 0; i < frames; i++) {
            float rl, rr;
            if (conv) { rl = revL[i]; rr = revR[i]; }
            else reverb->Process(wetIn[i], rl, rr);
            float l = (dry[i * 2] + rl) * master, r = (dry[i * 2 + 1] + rr) * master;
            float p = std::max(std::fabs(l), std::fabs(r));
            float need = p > threshold ? threshold / p : 1.0f;
            limGain += (need - limGain) * (need < limGain ? attack : release);
            out[i * 2] = SoftClip(l * limGain);
            out[i * 2 + 1] = SoftClip(r * limGain);
            if (limGain < minLimiter.load(std::memory_order_relaxed)) minLimiter.store(limGain, std::memory_order_relaxed);
        }
        activeVoices = (int)voices.size();
        if ((int)voices.size() > peakVoices) peakVoices = (int)voices.size();
    }

    void DataCallback(ma_device*, void* output, const void*, ma_uint32 frameCount) {
        Mix((float*)output, (int)frameCount);
    }

    void Enqueue(Cmd c) { std::lock_guard<std::mutex> lk(cmdLock); pending.push_back(std::move(c)); }
}

bool AudioEngine::Start() {
    reverb = new Reverb();
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 2;
    cfg.sampleRate = Rate;
    cfg.periodSizeInFrames = 480;      // 10 ms: snappy hits
    cfg.dataCallback = DataCallback;
    if (ma_device_init(nullptr, &cfg, &device) != MA_SUCCESS) return false;
    if (ma_device_start(&device) != MA_SUCCESS) { ma_device_uninit(&device); return false; }
    started = true;
    return true;
}

void AudioEngine::Stop() {
    if (!started) return;
    ma_device_uninit(&device);
    started = false;
    delete reverb; reverb = nullptr;
    delete conv; conv = nullptr;
    delete pendingConv.exchange(nullptr);
    delete retiredConv.exchange(nullptr);
}

bool AudioEngine::LoadHrtf(const std::string& dir) { return hrtf.Load(dir); }

void AudioEngine::SetSpace(const std::string& key) {
    space = SpaceFor(key);
    room = SimulateRoom(space);
    // air absorption cut-off per distance for this stage's temperature and humidity
    airReady = false;
    air = space.air;
    for (int i = 0; i <= 400; i++) airCutoff[i] = air.CutoffForDistance(i * 0.5f);
    airReady = true;
    auto* rc = new RoomConv();
    rc->l.SetIR(room.l); rc->r.SetIR(room.r);
    delete pendingConv.exchange(rc);
    delete retiredConv.exchange(nullptr);
}

void AudioEngine::RenderOffline(float* out, int frames) {
    if (started) return;
    if (!reverb) reverb = new Reverb();
    for (int done = 0; done < frames; done += 480) Mix(out + done * 2, std::min(480, frames - done));
}

bool AudioEngine::WriteWav(const std::string& path, const std::vector<float>& st) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
    uint32_t frames = (uint32_t)(st.size() / 2), dataBytes = frames * 4, riff = 36 + dataBytes, fmtLen = 16, rate = Rate, byteRate = Rate * 4;
    uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fmtLen, 4, 1, f);
    fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&byteRate, 4, 1, f); fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&dataBytes, 4, 1, f);
    for (float s : st) { int16_t v = (int16_t)std::clamp(s * 32767.0f, -32767.0f, 32767.0f); fwrite(&v, 2, 1, f); }
    fclose(f);
    return true;
}

const RoomIR& AudioEngine::CurrentRoom() { return room; }
const AcousticSpace& AudioEngine::CurrentSpace() { return space; }

int AudioEngine::Play(const BufPtr& data, float gain, float pitch, bool spatial, float x, float z, float send, bool loop, float fixedPan, float fadeIn, bool ambience, float y) {
    if (!data || data->empty()) return 0;
    Voice v;
    v.id = nextId++; v.data = data; v.rate = pitch; v.gain = gain; v.spatial = spatial;
    v.x = x; v.z = z; v.y = y; v.send = send; v.loop = loop; v.fixedPan = fixedPan; v.ambience = ambience;
    if (fadeIn > 0) { v.fadeGain = 0; v.fadeTarget = 1; v.fadeStep = 1.0f / (fadeIn * Rate); }
    int id = v.id;
    Enqueue({ CmdType::Play, std::move(v), 0, 0, 0 });
    return id;
}

int AudioEngine::PlayStereo(const BufPtr& left, const BufPtr& right, float gain, bool loop, float fadeIn, float send, bool ambience) {
    if (!left || left->empty()) return 0;
    Voice v;
    v.id = nextId++; v.data = left; v.dataR = right ? right : left; v.gain = gain; v.loop = loop; v.ambience = ambience; v.send = send;
    if (fadeIn > 0) { v.fadeGain = 0; v.fadeTarget = 1; v.fadeStep = 1.0f / (fadeIn * Rate); }
    int id = v.id;
    Enqueue({ CmdType::Play, std::move(v), 0, 0, 0 });
    return id;
}

void AudioEngine::FadeVoice(int id, float target, float seconds) { Enqueue({ CmdType::Fade, Voice{}, id, target, seconds }); }
void AudioEngine::FadeEffects(float seconds) { Enqueue({ CmdType::FadeEffects, Voice{}, 0, 0, seconds }); }
int AudioEngine::ActiveVoices() { return activeVoices; }
int AudioEngine::PeakVoices() { return peakVoices; }
int AudioEngine::StolenVoices() { return stolenVoices; }
float AudioEngine::MinLimiterGain() { return minLimiter; }
void AudioEngine::ResetStats() { peakVoices = activeVoices.load(); stolenVoices = 0; minLimiter = 1.0f; }
void AudioEngine::StopVoice(int id) { Enqueue({ CmdType::Stop, Voice{}, id, 0, 0 }); }

// ============================================================================ DSP helpers
namespace {
    std::mt19937 rng{ std::random_device{}() };
    float R01() { return std::uniform_real_distribution<float>(0, 1)(rng); }

    BufPtr Share(Buf b) { return std::make_shared<const Buf>(std::move(b)); }

    float Peak(const Buf& d) { float m = 0; for (float v : d) m = std::max(m, std::fabs(v)); return m; }

    Buf Normalize(const Buf& d, float peak) {
        float m = Peak(d);
        if (m < 1e-6f) return d;
        Buf o(d.size());
        float g = peak / m;
        for (size_t i = 0; i < d.size(); i++) o[i] = d[i] * g;
        return o;
    }

    Buf Repitch(const Buf& d, float pitch) {
        if (std::fabs(pitch - 1) < 0.001f || d.empty()) return d;
        // 4-point Hermite: keeps the highs crisp (straight-line interpolation dulls them)
        if (d.size() < 4) return d;
        size_t n = (size_t)(d.size() / pitch);
        Buf o(n);
        long long len = (long long)d.size();
        auto at = [&](long long i) { return d[(size_t)std::clamp(i, 0LL, len - 1)]; };
        for (size_t i = 0; i < n; i++) {
            double pos = i * (double)pitch; long long i1 = (long long)pos; float t = (float)(pos - i1);
            float xm1 = at(i1 - 1), x0 = at(i1), x1 = at(i1 + 1), x2 = at(i1 + 2);
            float c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
            o[i] = ((c3 * t + c2) * t + c1) * t + x0;
        }
        return o;
    }

    Buf MixAt(const Buf& a, const Buf* b, float bGain, float bDelaySeconds = 0) {
        if (!b || b->empty()) return a;
        size_t off = (size_t)(bDelaySeconds * Rate);
        Buf o(std::max(a.size(), b->size() + off), 0.0f);
        for (size_t i = 0; i < a.size(); i++) o[i] += a[i];
        for (size_t i = 0; i < b->size(); i++) o[i + off] += (*b)[i] * bGain;
        return o;
    }

    Buf HighPass(const Buf& d, float cutoff) {
        Buf o(d.size());
        float a = std::exp(-2 * Pi * cutoff / Rate), lp1 = 0, lp2 = 0;
        for (size_t i = 0; i < d.size(); i++) { lp1 = d[i] * (1 - a) + lp1 * a; lp2 = lp1 * (1 - a) + lp2 * a; o[i] = d[i] - lp2; }
        return o;
    }

    Buf LowPass(const Buf& d, float cutoff) {
        Buf o(d.size());
        float a = std::exp(-2 * Pi * cutoff / Rate), lp1 = 0, lp2 = 0;
        for (size_t i = 0; i < d.size(); i++) { lp1 = d[i] * (1 - a) + lp1 * a; lp2 = lp1 * (1 - a) + lp2 * a; o[i] = lp2; }
        return o;
    }

    // Soft saturation: thickens transients without hard clipping.
    Buf Drive(const Buf& d, float amount) {
        Buf o(d.size());
        float norm = 1.0f / std::tanh(amount);
        for (size_t i = 0; i < d.size(); i++) o[i] = std::tanh(d[i] * amount) * norm;
        return o;
    }

    Buf Cut(const Buf& d, float seconds) { size_t n = std::min(d.size(), (size_t)(seconds * Rate)); return Buf(d.begin(), d.begin() + n); }

    Buf Fade(const Buf& d, float inSec, float outSec) {
        Buf o = d;
        size_t a = std::min(o.size() / 2, (size_t)(inSec * Rate)), b = std::min(o.size() / 2, (size_t)(outSec * Rate));
        for (size_t i = 0; i < a; i++) o[i] *= (float)i / a;
        for (size_t i = 0; i < b; i++) o[o.size() - 1 - i] *= (float)i / b;
        return o;
    }

    Buf Rotate(const Buf& d, size_t by) { Buf o(d.size()); for (size_t i = 0; i < d.size(); i++) o[i] = d[(i + by) % d.size()]; return o; }

    // Makes a recording loop without a click: the tail is crossfaded into the head.
    Buf Seamless(const Buf& d, float xfSeconds) {
        if (d.size() < 16) return d;
        size_t xf = std::min(d.size() / 3, (size_t)(xfSeconds * Rate)), n = d.size() - xf;
        Buf o(d.begin(), d.begin() + n);
        for (size_t i = 0; i < xf; i++) { float t = (float)i / xf; o[i] = d[i] * std::sqrt(t) + d[n + i] * std::sqrt(1 - t); }
        return Normalize(o, 0.6f);
    }

    Buf TrimSilence(const Buf& d) {
        float peak = Peak(d);
        if (peak <= 0) return d;
        float th = peak * 0.02f;
        size_t a = 0; while (a < d.size() && std::fabs(d[a]) < th) a++;
        size_t b = d.size() - 1; while (b > a && std::fabs(d[b]) < th) b--;
        a = a > (size_t)(Rate / 500) ? a - Rate / 500 : 0;
        return Buf(d.begin() + a, d.begin() + b + 1);
    }

    // Cut a recording that holds several footsteps in a row into single steps (sharp rises in loudness).
    std::vector<Buf> Split(const Buf& d) {
        std::vector<Buf> out;
        if (d.empty()) return out;
        int win = Rate / 100, n = (int)(d.size() / win);
        std::vector<float> env(n);
        float mx = 0;
        for (int k = 0; k < n; k++) {
            double sum = 0;
            for (int i = 0; i < win; i++) { float v = d[(size_t)k * win + i]; sum += v * v; }
            env[k] = (float)std::sqrt(sum / win);
            mx = std::max(mx, env[k]);
        }
        std::vector<int> onsets;
        for (int k = 5; k < n; k++) {
            float before = 1e9f;
            for (int j = k - 5; j < k; j++) before = std::min(before, env[j]);
            if (env[k] > mx * 0.18f && env[k] > (before + mx * 0.01f) * 2.2f && (onsets.empty() || k - onsets.back() > 25)) onsets.push_back(k);
        }
        if (onsets.size() <= 1) { if (d.size() < (size_t)(Rate * 3 / 2)) out.push_back(d); return out; }
        for (size_t o = 0; o < onsets.size(); o++) {
            size_t start = (size_t)std::max(0, onsets[o] * win - win);
            size_t end = o + 1 < onsets.size() ? (size_t)(onsets[o + 1] * win - win) : std::min(d.size(), start + Rate * 2 / 5);
            end = std::min(end, start + (size_t)(Rate * 2 / 5));
            if (end <= start || end - start < (size_t)(Rate / 20)) continue;
            Buf seg(d.begin() + start, d.begin() + end);
            size_t fade = std::min(seg.size() / 4, (size_t)(Rate / 50));
            for (size_t i = 0; i < fade; i++) seg[seg.size() - 1 - i] *= (float)i / fade;
            out.push_back(std::move(seg));
        }
        return out;
    }

    // ---- decoding (miniaudio handles WAV/FLAC/MP3; stb_vorbis handles OGG) ----
    std::string sfxRoot;

    bool DecodeFile(const std::string& path, int channels, Buf& out) {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, (ma_uint32)channels, Rate);
        ma_decoder dec;
        if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) return false;
        out.clear();
        float chunk[4096 * 2];
        for (;;) {
            ma_uint64 got = 0;
            ma_decoder_read_pcm_frames(&dec, chunk, 4096, &got);
            if (got == 0) break;
            out.insert(out.end(), chunk, chunk + got * channels);
        }
        ma_decoder_uninit(&dec);
        return !out.empty();
    }

    std::mutex cacheLock;
    std::unordered_map<std::string, Buf> cache;   // mono decodes during Build()

    const Buf* Load(const std::string& name) {
        {
            std::lock_guard<std::mutex> lk(cacheLock);
            auto it = cache.find(name);
            if (it != cache.end()) return it->second.empty() ? nullptr : &it->second;
        }
        Buf b;
        if (DecodeFile(sfxRoot + "/" + name, 1, b)) { b = TrimSilence(b); Sfx::loadedFiles++; }
        std::lock_guard<std::mutex> lk(cacheLock);
        auto& slot = cache[name] = std::move(b);
        return slot.empty() ? nullptr : &slot;
    }

    std::vector<std::string> Prefixed(const std::string& prefix) {
        std::vector<std::string> names;
        for (auto& e : fs::directory_iterator(sfxRoot))
            if (e.is_regular_file() && e.path().filename().string().rfind(prefix, 0) == 0) names.push_back(e.path().filename().string());
        std::sort(names.begin(), names.end());
        return names;
    }

    BufSet ToSet(const std::vector<Buf>& v) { BufSet s; for (auto& b : v) if (!b.empty()) s.push_back(Share(b)); return s; }
}

// ============================================================================ sound bank
BufSet Sfx::hit[AttackCount], Sfx::blockBy[AttackCount], Sfx::crouchBlockBy[AttackCount], Sfx::swingBy[AttackCount];
BufSet Sfx::step[SurfaceCount], Sfx::landOn[SurfaceCount], Sfx::fallOn[SurfaceCount];
BufSet Sfx::wearStep[FootwearCount][SurfaceCount], Sfx::wearLand[FootwearCount][SurfaceCount];
BufSet Sfx::guardHigh, Sfx::guardLow;
BufSet Sfx::voice[2][VoiceKinds];
BufSet Sfx::bloodDrop[SurfaceCount], Sfx::bloodSplat[SurfaceCount], Sfx::bloodOnBody;
BufSet Sfx::boneBreak, Sfx::wetBreak, Sfx::fleshTear, Sfx::goreSplat, Sfx::arterial, Sfx::bloodPour, Sfx::gurgle;
BufSet Sfx::liquidStep, Sfx::stickyStep, Sfx::breath[2], Sfx::clothMove;
BufSet Sfx::mkDecap, Sfx::mkGush, Sfx::mkSplat, Sfx::goreThump, Sfx::bloodStep, Sfx::bloodSplash;
const char* Sfx::FootwearName(int w) {
    static const char* n[] = { "Barefoot", "Sneakers", "Leather shoes", "Boots", "High heels", "Slippers" };
    return n[std::clamp(w, 0, FootwearCount - 1)];
}
const char* Sfx::FootwearInfo(int w) {
    static const char* n[] = { "soft pats of bare skin on hard floors", "rubber soles, an odd squeak on tile and wood", "the click of a leather heel and sole",
                               "heavy hard soles", "the sharp click of a heel tip", "soft soles scuffing" };
    return n[std::clamp(w, 0, FootwearCount - 1)];
}
BufSet Sfx::crouchRustle, Sfx::owls;
BufPtr Sfx::ko, Sfx::bellRound, Sfx::bellFinal, Sfx::matchGong, Sfx::bellDistant, Sfx::menuMove, Sfx::menuSelect, Sfx::refill;
BufPtr Sfx::nightBed, Sfx::wind, Sfx::windB, Sfx::crickets, Sfx::cricketsB, Sfx::fireA, Sfx::fireB;
bool Sfx::boneCrunch = false;
int Sfx::loadedFiles = 0;
double Sfx::loadMs = 0;
std::vector<StageSound> Sfx::backgrounds;

static BufSet hitClean[Sfx::AttackCount], hitBone[Sfx::AttackCount];

void Sfx::SetBoneCrunch(bool on) {
    boneCrunch = on;
    for (int i = 0; i < AttackCount; i++) hit[i] = on ? hitBone[i] : hitClean[i];
}

BufPtr Sfx::Pick(const BufSet& set) {
    static std::map<const BufSet*, size_t> last;
    if (set.empty()) return nullptr;
    size_t i = (size_t)(R01() * set.size()) % set.size();
    auto it = last.find(&set);
    if (set.size() > 1 && it != last.end() && i == it->second) i = (i + 1 + (size_t)(R01() * (set.size() - 1))) % set.size();
    last[&set] = i;
    return set[i];
}

float Sfx::Vary(float amount) { return 1.0f + (R01() * 2 - 1) * amount; }

const char* Sfx::Credits() {
    return "Sound credits. Hit impacts: Free Kick and Punch Impact Sound Effects Library by Henri K. W. Rapp, henrirapp.com, licensed CC BY 3.0. "
           "Footsteps: Footsteps SFX Free by heyheythere, heyheythere.itch.io, licensed CC BY 4.0. "
           "Steps in sand by Fantozzi, freesound.org, and a beach walk by Peludo, OpenGameArt.org, both public domain CC0. "
           "Voices, from OpenGameArt.org, all public domain CC0: Kaito, strain, hurt and jump sounds by qubodup and grunts by HaelDB; "
           "Vex, the RPG voice starter pack by cicifyre and hurt grunts and groans by Nocturnal Vanguard. "
           "Gore, from OpenGameArt.org, CC0: fleshy and deep bone breaks by Zane Little Music, ripping into meat by Eldritch Grim, wet squish impacts by Independent.nu, "
           "squish sounds by EZduzziteh; cloth movement by HaelDB; body falls on the floor by qubodup. "
           "Footsteps on stone, wood, grass, gravel, dirt, water, snow and mud, jump landings, bone crack foley, splashes, punches, body falls, whooshes, gongs, bells, "
           "night ambience, wind, insects, owls, fire and 15 stage backgrounds recorded by BigSoundBank.com, Joseph Sardin and contributors, public domain CC0. "
           "Speech: NVDA controller client by NV Access. Path tracing: NVIDIA RTX Path Tracing SDK.";
}

bool Sfx::Build(const std::string& sfxDir) {
    auto t0 = std::chrono::steady_clock::now();
    sfxRoot = sfxDir;
    if (!fs::exists(sfxRoot)) return false;

    // decode every non-background file up front, across all CPU cores
    std::vector<std::string> all;
    for (auto& e : fs::directory_iterator(sfxRoot)) {
        auto n = e.path().filename().string();
        auto ext = e.path().extension().string();
        if ((ext == ".ogg" || ext == ".wav") && n.rfind("amb_", 0) != 0) all.push_back(n);
    }
    {
        std::atomic<size_t> next{ 0 };
        std::vector<std::thread> pool;
        unsigned workers = std::max(2u, std::thread::hardware_concurrency());
        for (unsigned w = 0; w < workers; w++) pool.emplace_back([&] { for (size_t i; (i = next++) < all.size();) Load(all[i]); });
        for (auto& t : pool) t.join();
    }

    auto LoadBuf = [](const std::string& n) -> const Buf* { return Load(n); };
    auto henri = [&](std::initializer_list<int> ids) { std::vector<Buf> v; char b[32]; for (int i : ids) { std::snprintf(b, sizeof b, "henri_%02d.wav", i); if (auto d = LoadBuf(b)) v.push_back(Normalize(*d, 0.95f)); } return v; };
    auto PitchSet = [](const std::vector<Buf>& set, float pitch) { std::vector<Buf> o; for (auto& d : set) o.push_back(Repitch(d, pitch)); return o; };

    // ---- hits: studio body impacts (sorted by weight, analysed offline) + optional low-passed bone crack ----
    std::vector<Buf> bones;
    for (const char* n : { "bsb_0596.ogg", "bsb_1408.ogg", "bsb_1409.ogg" }) if (auto d = LoadBuf(n)) bones.push_back(LowPass(*d, 2500));
    auto crunchy = [&](const std::vector<Buf>& body, float crunch, float drive) {
        std::vector<Buf> out;
        for (size_t i = 0; i < body.size(); i++) {
            Buf mix = body[i];
            if (!bones.empty() && crunch > 0) { Buf b = Cut(bones[i % bones.size()], 0.5f); mix = MixAt(mix, &b, crunch, 0.004f); }
            // only a touch of saturation: heavy drive is what made the hits sound like a produced trailer rather than a body being struck
            out.push_back(Normalize(Drive(Normalize(mix, 1), 1.0f + (drive - 1.0f) * 0.3f), 0.97f));
        }
        return out;
    };
    auto light = henri({ 26, 36, 35, 34, 7, 19, 15, 12 });
    auto medium = henri({ 28, 27, 31, 33, 32, 10, 30, 11, 3 });
    auto heavy = henri({ 6, 24, 20, 13, 2, 22, 5, 14, 16 });
    auto heaviest = henri({ 8, 21, 4, 23, 1, 9, 25, 39, 29, 18 });
    auto lowKickBody = PitchSet(medium, 1.15f); for (auto& d : lowKickBody) d = HighPass(d, 140);
    for (int bone = 0; bone < 2; bone++) {
        BufSet* dest = bone ? hitBone : hitClean;
        auto BoneAmt = [bone](float a) { return bone ? a : 0.0f; };
        dest[(int)AttackId::FrontPunch] = ToSet(crunchy(light, BoneAmt(0.10f), 1.6f));
        dest[(int)AttackId::FrontKick] = ToSet(crunchy(medium, BoneAmt(0.25f), 1.8f));
        dest[(int)AttackId::BackPunch] = ToSet(crunchy(heavy, BoneAmt(0.35f), 2.1f));
        dest[(int)AttackId::BackKick] = ToSet(crunchy(heaviest, BoneAmt(0.40f), 2.3f));
        dest[(int)AttackId::AirKick] = ToSet(crunchy(PitchSet(medium, 0.95f), BoneAmt(0.25f), 1.9f));
        dest[(int)AttackId::CrouchPunch] = ToSet(crunchy(PitchSet(light, 1.06f), BoneAmt(0.08f), 1.5f));
        dest[(int)AttackId::Uppercut] = ToSet(crunchy(PitchSet(heavy, 0.94f), BoneAmt(0.45f), 2.3f));
        dest[(int)AttackId::LowKick] = ToSet(crunchy(lowKickBody, BoneAmt(0.30f), 1.7f));
        dest[(int)AttackId::Sweep] = ToSet(crunchy(PitchSet(medium, 0.9f), BoneAmt(0.20f), 1.9f));
        dest[(int)AttackId::Overhead] = ToSet(crunchy(PitchSet(heaviest, 0.9f), BoneAmt(0.50f), 2.5f));
    }
    SetBoneCrunch(boneCrunch);
    auto koHits = crunchy(henri({ 37, 38 }), 0, 2.5f);

    // ---- blocks: muffled impact (no chest thump) plus a soft slap on the guard ----
    std::vector<Buf> guardSlaps;
    for (int i = 2459; i <= 2468; i++) { char b[32]; std::snprintf(b, sizeof b, "bsb_%04d.ogg", i); if (auto d = LoadBuf(b)) guardSlaps.push_back(*d); }
    for (const char* n : { "bsb_0806.ogg", "bsb_0597.ogg" }) if (auto d = LoadBuf(n)) { auto parts = Split(*d); for (size_t k = 0; k < parts.size() && k < 3; k++) guardSlaps.push_back(parts[k]); }
    auto guard = [&](const BufSet& src, float pitch, float gain) {
        BufSet out;
        for (size_t i = 0; i < src.size(); i++) {
            Buf body = HighPass(Repitch(*src[i], pitch), 320);
            Buf slap = guardSlaps.empty() ? Buf{} : LowPass(HighPass(guardSlaps[i % guardSlaps.size()], 200), 3500);
            out.push_back(Share(Normalize(MixAt(body, &slap, 0.45f), gain)));
        }
        return out;
    };
    BufSet lightBlock = guard(hitClean[(int)AttackId::FrontPunch], 1.18f, 0.7f);
    BufSet heavyBlock = guard(hitClean[(int)AttackId::BackPunch], 1.1f, 0.82f);
    BufSet kickBlock = guard(hitClean[(int)AttackId::FrontKick], 1.1f, 0.75f);
    for (int a = 1; a < AttackCount; a++) {
        const AttackData& d = Sim::Attack((AttackId)a);
        blockBy[a] = d.heavy ? heavyBlock : d.light ? lightBlock : kickBlock;
        crouchBlockBy[a].clear();   // crouching block: forearms low and close, duller and lower
        for (auto& b : blockBy[a]) crouchBlockBy[a].push_back(Share(Normalize(Repitch(*b, 0.86f), 0.8f)));
    }

    // ---- footsteps per surface: natural field recordings (BigSoundBank), never pitch-shifted ----
    // The heyheythere studio shoe foley is only a fallback where no field recording of that surface exists
    // (sand, the iron grate). A walk's steps keep their natural differences in loudness: each recording is
    // levelled as a whole, then cut into steps, instead of forcing every step to the same peak.
    auto walk = [](const Buf& d) { std::vector<Buf> v; for (auto& s : Split(Normalize(d, 0.6f))) v.push_back(Fade(s, 0.0005f, 0.03f)); return v; };
    auto hey = [&](std::initializer_list<const char*> names) { std::vector<Buf> v; for (auto n : names) if (auto d = LoadBuf(std::string("hey_") + n + ".wav")) for (auto& s : walk(*d)) v.push_back(s); return v; };
    auto lib = [&](std::initializer_list<const char*> ids) { std::vector<Buf> v; for (auto id : ids) if (auto d = LoadBuf(std::string("library/bsb_") + id + ".ogg")) for (auto& s : walk(*d)) v.push_back(s); return v; };
    auto baked = [&](const char* group) {   // single steps already cut from BigSoundBank walks: level the group together
        std::vector<Buf> v; for (auto& n : Prefixed(std::string("step_") + group + "_")) if (auto d = LoadBuf(n)) v.push_back(*d);
        float mx = 0; for (auto& d : v) mx = std::max(mx, Peak(d));
        if (mx > 0) for (auto& d : v) for (auto& x : d) x *= 0.6f / mx;
        return v;
    };
    auto join = [](std::vector<Buf> a, const std::vector<Buf>& b) { a.insert(a.end(), b.begin(), b.end()); return a; };
    auto steps = [](const std::vector<Buf>& v) { BufSet s; for (auto& d : v) if (!d.empty() && Peak(d) > 0.2f) s.push_back(Share(d)); return s; };   // drop scraps the splitter cut from between steps
    step[(int)Surface::Stone] = steps(baked("stone"));
    step[(int)Surface::Wood] = steps(join(baked("wood"), lib({ "0181" })));          // + barefoot on wooden stairs
    step[(int)Surface::Grass] = steps(baked("grass"));
    step[(int)Surface::Gravel] = steps(baked("gravel"));
    step[(int)Surface::Dirt] = steps(baked("dirt"));
    step[(int)Surface::Water] = steps(baked("water"));
    {   // no field recording of an iron grate: the three recordings we have, plus lighter footfalls of each
        // (a softer step is quieter and duller, not higher or lower pitched)
        auto m = join(baked("metal"), hey({ "walk_grate_01", "walk_metal_01" }));
        size_t n = m.size();
        for (size_t i = 0; i < n; i++) { Buf soft = LowPass(m[i], 3200); float g = 0.6f / std::max(1e-6f, Peak(soft)) * 0.6f; for (auto& x : soft) x *= g; m.push_back(soft); }
        step[(int)Surface::Metal] = steps(m);
    }
    std::vector<Buf> sand;   // Fantozzi's left and right steps in sand (CC0) + a walk along a beach (OpenGameArt, CC0)
    for (const char* n : { "fantozzi_sandl1.flac", "fantozzi_sandl2.flac", "fantozzi_sandl3.flac", "fantozzi_sandr1.flac", "fantozzi_sandr2.flac", "fantozzi_sandr3.flac" })
        if (auto d = LoadBuf(n)) sand.push_back(*d);
    { float mx = 0; for (auto& d : sand) mx = std::max(mx, Peak(d)); if (mx > 0) for (auto& d : sand) for (auto& x : d) x *= 0.6f / mx; }
    if (auto d = LoadBuf("oga_beach_sand_steps.mp3")) for (auto& s : walk(HighPass(*d, 60))) sand.push_back(s);
    step[(int)Surface::Sand] = steps(sand.size() >= 4 ? sand : join(sand, hey({ "walk_sand_01" })));
    step[(int)Surface::Snow] = steps(baked("snow"));
    step[(int)Surface::Mud] = steps(baked("mud"));
    step[(int)Surface::Tile] = steps(join(lib({ "0179" }), baked("stone")));       // soft slippers on tiles, closest to bare feet
    // too few natural steps for a surface: fall back to the studio set rather than repeat the same two
    if (step[(int)Surface::Dirt].size() < 4) step[(int)Surface::Dirt] = steps(join(baked("dirt"), hey({ "walk_dirt_01" })));
    if (step[(int)Surface::Mud].size() < 4) step[(int)Surface::Mud] = steps(join(baked("mud"), hey({ "walk_mud_01" })));
    if (step[(int)Surface::Water].size() < 4) step[(int)Surface::Water] = steps(join(baked("water"), hey({ "walk_puddle_01" })));
    auto landGrass = baked("landgrass"), landWood = baked("landwood");
    std::vector<Buf> splashSmall, splashBig, bodyFalls;
    for (int i = 1529; i <= 1531; i++) { char b[32]; std::snprintf(b, sizeof b, "bsb_%d.ogg", i); if (auto d = LoadBuf(b)) splashSmall.push_back(Fade(Cut(*d, 1.2f), 0.001f, 0.4f)); }
    for (int i : { 1519, 1521 }) { char b[32]; std::snprintf(b, sizeof b, "bsb_%d.ogg", i); if (auto d = LoadBuf(b)) splashBig.push_back(Fade(Cut(*d, 2.5f), 0.001f, 0.8f)); }
    for (int i = 2452; i <= 2456; i++) { char b[32]; std::snprintf(b, sizeof b, "bsb_%04d.ogg", i); if (auto d = LoadBuf(b)) bodyFalls.push_back(*d); }
    for (int i = 1; i <= 12; i++) {   // qubodup's wet towel slapped on a floor: the slap of bare skin and limbs landing (CC0)
        char b[80]; std::snprintf(b, sizeof b, "oga/impact/12-wet-tow_wet_towel_on_floor-%02d.flac", i);
        if (auto d = LoadBuf(b)) if (!bodyFalls.empty()) bodyFalls.push_back(MixAt(bodyFalls[i % std::min<size_t>(5, bodyFalls.size())], d, 0.6f, 0.01f));
    }
    auto hard = [](int s) { return s == (int)Surface::Stone || s == (int)Surface::Tile || s == (int)Surface::Metal || s == (int)Surface::Wood; };
    for (int s = 0; s < SurfaceCount; s++) {
        if (step[s].empty()) step[s] = step[(int)Surface::Stone];
        if (step[s].empty()) continue;
        const BufSet& st = step[s];
        std::vector<Buf> lands;
        if (s == (int)Surface::Grass) lands = landGrass;
        if (s == (int)Surface::Wood) lands = landWood;
        // landing from a jump: both bare feet coming down a moment apart, as recorded (no pitch shifting, no studio thud)
        for (int i = 0; i < 4; i++) {
            const Buf& a = *st[i % st.size()]; const Buf& b = *st[(i + 3) % st.size()];
            Buf feet = MixAt(a, &b, 0.7f + 0.1f * (i % 3), 0.022f + 0.009f * i);
            if (s == (int)Surface::Water && !splashSmall.empty()) feet = MixAt(feet, &splashSmall[i % splashSmall.size()], 0.8f);
            lands.push_back(feet);
        }
        landOn[s].clear(); for (auto& d : lands) landOn[s].push_back(Share(Normalize(d, 0.9f)));
        fallOn[s].clear();
        for (size_t i = 0; i < std::max<size_t>(1, bodyFalls.size()); i++) {
            if (bodyFalls.empty()) break;
            Buf tex = s == (int)Surface::Water && !splashBig.empty() ? splashBig[i % splashBig.size()] : *st[(i * 2) % st.size()];
            float tg = s == (int)Surface::Water ? 1.1f : hard(s) ? 0.35f : 0.65f;
            fallOn[s].push_back(Share(Normalize(MixAt(bodyFalls[i], &tex, tg, 0.015f), 0.97f)));
        }
    }

    // ---- footwear (hard floors and water; soft ground keeps its field recordings for every footwear) ----
    {
        const int Stone = (int)Surface::Stone, Tile = (int)Surface::Tile, Wood = (int)Surface::Wood, Metal = (int)Surface::Metal, Water = (int)Surface::Water;
        auto level = [](std::vector<Buf> v) { float mx = 0; for (auto& d : v) mx = std::max(mx, Peak(d)); if (mx > 0) for (auto& d : v) for (auto& x : d) x *= 0.6f / mx; return v; };
        auto hp = [](std::vector<Buf> v, float c) { for (auto& d : v) d = HighPass(d, c); return v; };
        auto soft = [](std::vector<Buf> v) { for (auto& d : v) { d = LowPass(d, 3200); float g = 0.6f / std::max(1e-6f, Peak(d)) * 0.55f; for (auto& x : d) x *= g; } return v; };
        // bare feet on a hard floor: a soft pat of skin (barefoot on wooden stairs; feet in soft slippers);
        // on stone and tile without the boom of the wooden stairs under them
        auto bare = join(lib({ "0181" }), lib({ "0373" }));
        wearStep[Barefoot][Wood] = steps(level(bare));
        wearStep[Barefoot][Stone] = wearStep[Barefoot][Tile] = steps(level(hp(bare, 260)));
        wearStep[Barefoot][Metal] = steps(soft(join(baked("metal"), hey({ "walk_grate_01", "walk_metal_01" }))));
        // sneakers: rubber soles, with the odd squeak on smooth tile and wood
        auto sneak = join(hey({ "sneakers_wood_01", "walk_concrete_02", "run_concrete_02", "sneak_concrete_01" }), lib({ "3440", "3441" }));
        std::vector<Buf> squeaks; for (int i = 3447; i <= 3451; i++) if (auto d = LoadBuf("library/bsb_" + std::to_string(i) + ".ogg")) squeaks.push_back(Fade(Cut(TrimSilence(*d), 0.5f), 0.001f, 0.08f));
        auto withSqueak = [&](std::vector<Buf> v) { size_t n = v.size(); for (size_t i = 0; i < n && !squeaks.empty(); i += 3) v.push_back(MixAt(v[i], &squeaks[i % squeaks.size()], 0.35f, 0.02f)); return v; };
        wearStep[Sneakers][Stone] = steps(level(sneak));
        wearStep[Sneakers][Tile] = wearStep[Sneakers][Wood] = steps(level(withSqueak(sneak)));
        wearStep[Sneakers][Metal] = steps(join(baked("metal"), hey({ "walk_grate_01" })));
        // leather-soled shoes: the heel and sole click of ordinary shoes
        wearStep[Shoes][Stone] = steps(join(lib({ "0514", "1318", "1319", "0606" }), baked("stone")));
        wearStep[Shoes][Tile] = steps(lib({ "0514", "1318", "1319" }));
        wearStep[Shoes][Wood] = steps(join(lib({ "0376", "0165", "1515", "1516", "1517", "1518" }), baked("wood")));
        wearStep[Shoes][Metal] = steps(join(baked("metal"), hey({ "walk_metal_01", "walk_grate_01" })));
        // boots: heavy hard soles (the heaviest hard-soled recordings there are; no field recording of boots exists here)
        wearStep[Boots][Stone] = wearStep[Boots][Tile] = steps(join(hey({ "walk_concrete_02", "run_concrete_02", "scuff_concrete_01" }), lib({ "0606" })));
        wearStep[Boots][Wood] = steps(join(hey({ "walk_wood_01", "walk_old_wood_01" }), lib({ "1515", "1516" })));
        wearStep[Boots][Metal] = steps(join(baked("metal"), hey({ "walk_metal_01", "walk_grate_01" })));
        // high heels: the sharp click of the heel tip
        auto heels = lib({ "0166", "2627", "2628", "2629", "2630" });
        wearStep[Heels][Stone] = wearStep[Heels][Tile] = wearStep[Heels][Wood] = wearStep[Heels][Metal] = steps(heels);
        // slippers: soft soles scuffing
        wearStep[Slippers][Stone] = wearStep[Slippers][Tile] = steps(level(lib({ "0179", "0373" })));
        wearStep[Slippers][Wood] = steps(level(lib({ "0180", "0373" })));
        wearStep[Slippers][Metal] = wearStep[Barefoot][Metal];
        // in the stream, shoes slosh: recorded shoes in water
        auto shodWater = join(lib({ "0690" }), baked("water"));
        for (int w : { (int)Sneakers, (int)Shoes, (int)Boots, (int)Heels, (int)Slippers }) wearStep[w][Water] = steps(shodWater);
        // landings with each footwear: both feet coming down a moment apart
        for (int w = 0; w < FootwearCount; w++) for (int s = 0; s < SurfaceCount; s++) {
            const BufSet& st = wearStep[w][s];
            if (st.size() < 2) { wearStep[w][s].clear(); continue; }   // too few: use the surface's own set
            for (int i = 0; i < 4; i++) {
                Buf feet = MixAt(*st[i % st.size()], st[(i + 1) % st.size()].get(), 0.75f, 0.022f + 0.009f * i);
                if (s == Water && !splashSmall.empty()) feet = MixAt(feet, &splashSmall[i % splashSmall.size()], 0.8f);
                wearLand[w][s].push_back(Share(Normalize(feet, 0.9f)));
            }
        }
    }

    // ---- guard: raising the hands to block (sleeves, skin, the shift of weight) ----
    {
        std::vector<Buf> cloth;
        for (const char* n : { "oga/cloth/footsteps-_step_cloth1.ogg", "oga/cloth/footsteps-_step_cloth2.ogg", "oga/cloth/footsteps-_step_cloth3.ogg", "oga/cloth/footsteps-_step_cloth4.ogg" })
            if (auto d = LoadBuf(n)) cloth.push_back(Fade(*d, 0.002f, 0.05f));
        for (size_t i = 0; i < cloth.size(); i++) {
            guardHigh.push_back(Share(Normalize(HighPass(cloth[i], 300), 0.32f)));
            Buf low = cloth[i];
            static std::vector<Buf> rustle;
            if (rustle.empty()) if (auto d = LoadBuf("bsb_0013.ogg")) for (auto& p : Split(*d)) rustle.push_back(LowPass(Fade(p, 0.004f, 0.08f), 2800));
            if (!rustle.empty()) low = MixAt(low, &rustle[i % rustle.size()], 0.8f, 0.03f);
            guardLow.push_back(Share(Normalize(low, 0.36f)));
        }
    }

    // ---- breathing (one breath at a time) and cloth moving with the body ----
    {
        auto breaths = [&](const char* file) {
            std::vector<Buf> out; auto d = LoadBuf(file); if (!d) return out;
            int win = Rate / 100, n = (int)(d->size() / win); float pk = Peak(*d); if (pk <= 0) return out;
            std::vector<bool> loud(n);
            for (int k = 0; k < n; k++) { float m = 0; for (int i = 0; i < win; i++) m = std::max(m, std::fabs((*d)[(size_t)k * win + i])); loud[k] = m > pk * 0.08f; }
            for (int k = 0; k < n;) {
                while (k < n && !loud[k]) k++;
                int a = k, quiet = 0;
                while (k < n && quiet < 8) { quiet = loud[k] ? 0 : quiet + 1; k++; }
                int b = k - quiet;
                if (b - a >= 15 && b - a < 150) out.push_back(Fade(Buf(d->begin() + (size_t)std::max(0, a - 3) * win, d->begin() + (size_t)std::min(n, b + 6) * win), 0.01f, 0.08f));
            }
            return out;
        };
        for (auto& b : breaths("library/bsb_1103.ogg")) breath[0].push_back(Share(Normalize(b, 0.4f)));   // a breathless man
        for (auto& b : breaths("library/bsb_2195.ogg")) breath[0].push_back(Share(Normalize(b, 0.35f)));
        for (auto& b : breaths("library/bsb_1345.ogg")) breath[1].push_back(Share(Normalize(b, 0.4f)));   // a breathless woman
        if (breath[1].empty()) breath[1] = breath[0];
        for (const char* n : { "oga/cloth/footsteps-_step_cloth1.ogg", "oga/cloth/footsteps-_step_cloth2.ogg", "oga/cloth/footsteps-_step_cloth3.ogg", "oga/cloth/footsteps-_step_cloth4.ogg",
                               "oga/cloth/footsteps-_step_lth1.ogg", "oga/cloth/footsteps-_step_lth2.ogg" })
            if (auto d = LoadBuf(n)) clothMove.push_back(Share(Normalize(LowPass(*d, 4000), 0.18f)));
    }

    // ---- voices: one performer per fighter, played as recorded ----
    {
        auto folder = [&](const std::string& sub, const char* prefix) {
            std::vector<std::string> names;
            std::error_code ec;
            for (auto& e : fs::directory_iterator(sfxRoot + "/" + sub, ec)) { auto n = e.path().filename().string(); if (n.find(prefix) != std::string::npos) names.push_back(sub + "/" + n); }
            std::sort(names.begin(), names.end());
            std::vector<Buf> v; for (auto& n : names) if (auto d = LoadBuf(n)) v.push_back(*d);
            return v;
        };
        // a recording holding several cries in a row -> one cry each (cut at the silences between them)
        auto phrases = [](const Buf& d) {
            std::vector<Buf> out; int win = Rate / 100; int n = (int)(d.size() / win);
            float pk = Peak(d); if (pk <= 0) return out;
            std::vector<bool> loud(n);
            for (int k = 0; k < n; k++) { float m = 0; for (int i = 0; i < win; i++) m = std::max(m, std::fabs(d[(size_t)k * win + i])); loud[k] = m > pk * 0.05f; }
            int k = 0;
            while (k < n) {
                while (k < n && !loud[k]) k++;
                int a = k, quiet = 0;
                while (k < n && quiet < 15) { quiet = loud[k] ? 0 : quiet + 1; k++; }
                int b = k - quiet;
                if (b - a >= 12) out.push_back(Fade(Buf(d.begin() + (size_t)std::max(0, a - 2) * win, d.begin() + (size_t)std::min(n, b + 4) * win), 0.003f, 0.06f));
            }
            return out;
        };
        auto put = [](BufSet& set, const Buf& d, float peak) { set.push_back(Share(Normalize(d, peak))); };
        auto byLength = [](std::vector<Buf> v) { std::sort(v.begin(), v.end(), [](const Buf& a, const Buf& b) { return a.size() < b.size(); }); return v; };
        // Kaito: qubodup's strain / hurt / pain / jump cries, shortest are efforts, longest are pain; HaelDB's short grunts
        auto k = byLength(folder("oga/kaito", "slightscream"));
        for (size_t i = 0; i < k.size(); i++) {
            float t = (float)i / std::max<size_t>(1, k.size() - 1);
            if (t < 0.34f) { put(voice[0][VoHeavy], k[i], 0.8f); put(voice[0][VoJump], k[i], 0.6f); }
            else if (t < 0.7f) put(voice[0][VoPain], k[i], 0.75f);
            else { put(voice[0][VoBigPain], k[i], 0.85f); put(voice[0][VoKO], k[i], 0.85f); }
        }
        for (auto& d : folder("oga/kaito", "3grunt")) put(voice[0][VoEffort], d, 0.6f);
        // Vex: cicifyre's attack, damaged and jump takes; Nocturnal Vanguard's hurt grunts and groans for heavy hits and the knockout
        for (auto& d : folder("oga/vex", "attack")) { put(voice[1][VoEffort], d, 0.6f); put(voice[1][VoHeavy], d, 0.75f); }
        for (auto& d : folder("oga/vex", "damaged")) put(voice[1][VoPain], d, 0.75f);
        for (auto& d : folder("oga/vex", "jump")) put(voice[1][VoJump], d, 0.6f);
        for (auto& g : folder("oga/vex", "groans")) {
            auto parts = byLength(phrases(g));
            for (size_t i = 0; i < parts.size(); i++) {
                put(voice[1][VoBigPain], parts[i], 0.8f);
                if (i + 3 >= parts.size()) put(voice[1][VoKO], parts[i], 0.85f);   // the longest groans
            }
        }
        for (int p = 0; p < 2; p++) for (int v = 0; v < VoiceKinds; v++)   // never leave a kind silent
            if (voice[p][v].empty()) voice[p][v] = voice[p][v == VoBigPain || v == VoKO ? VoPain : VoEffort];
    }

    // ---- blood landing and gore ----
    {
        auto lb = [&](std::initializer_list<int> ids) { std::vector<Buf> v; for (int id : ids) { char b[48]; std::snprintf(b, sizeof b, "library/bsb_%04d.ogg", id); if (auto d = LoadBuf(b)) for (auto& s : Split(*d)) v.push_back(Fade(s, 0.0005f, 0.04f)); } return v; };
        auto drops = lb({ 1384, 1385, 1386, 1387 }), metalDrops = lb({ 1382, 1383 });
        std::vector<Buf> splats;
        for (int i = 1; i <= 8; i++) { char b[64]; std::snprintf(b, sizeof b, "oga/gore/8-wet-squi_impactsplat%02d.mp3.flac", i); if (auto d = LoadBuf(b)) splats.push_back(*d); }
        auto make = [&](const std::vector<Buf>& src, float lp, float hpC, float peak) { BufSet s; for (auto& d : src) { Buf x = d; if (lp > 0) x = LowPass(x, lp); if (hpC > 0) x = HighPass(x, hpC); s.push_back(Share(Normalize(x, peak))); } return s; };
        for (int s = 0; s < SurfaceCount; s++) {
            switch ((Surface)s) {
            case Surface::Stone: case Surface::Tile: bloodDrop[s] = make(drops, 0, 0, 0.35f); bloodSplat[s] = make(splats, 0, 0, 0.5f); break;
            case Surface::Metal: bloodDrop[s] = make(metalDrops.empty() ? drops : metalDrops, 0, 0, 0.35f); bloodSplat[s] = make(splats, 0, 0, 0.5f); break;
            case Surface::Wood: bloodDrop[s] = make(drops, 2500, 0, 0.3f); bloodSplat[s] = make(splats, 3000, 0, 0.45f); break;
            case Surface::Water: bloodDrop[s] = make(drops, 0, 0, 0.4f); bloodSplat[s] = make(splashSmall, 0, 0, 0.35f); break;
            case Surface::Gravel: bloodDrop[s] = make(drops, 2000, 300, 0.18f); bloodSplat[s] = make(splats, 2200, 0, 0.35f); break;
            default:   // soft ground soaks the blood up almost silently: a dull pat
                bloodDrop[s] = make(drops, 900, 0, 0.12f); bloodSplat[s] = make(splats, 1200, 0, 0.3f); break;
            }
        }
        bloodOnBody = make(splats, 2500, 0, 0.25f);
        auto gfolder = [&](const char* prefix, float peak) { BufSet s; std::error_code ec; std::vector<std::string> n;
            for (auto& e : fs::directory_iterator(sfxRoot + "/oga/gore", ec)) { auto f = e.path().filename().string(); if (f.find(prefix) != std::string::npos) n.push_back("oga/gore/" + f); }
            std::sort(n.begin(), n.end()); for (auto& f : n) if (auto d = LoadBuf(f)) s.push_back(Share(Normalize(*d, peak))); return s; };
        boneBreak = gfolder("Deep_Break", 0.8f);
        wetBreak = gfolder("Wet_Break", 0.85f);
        fleshTear = gfolder("rippingintomeat", 0.8f);
        goreSplat = gfolder("squish", 0.7f);
        for (auto& b : gfolder("impactsplat", 0.75f)) goreSplat.push_back(b);
        // arterial bleeding: spurts of liquid with each heartbeat, then a pour onto the ground
        // arterial spurts: real jets of liquid (a water pistol firing), duller than water because blood is thicker
        for (auto& d : lb({ 473 })) arterial.push_back(Share(Normalize(LowPass(Fade(d, 0.002f, 0.06f), 7500), 0.55f)));
        if (arterial.empty()) for (auto& d : lb({ 44, 43 })) arterial.push_back(Share(Normalize(LowPass(d, 3500), 0.5f)));
        for (int id : { 563, 204, 205 }) { char b[48]; std::snprintf(b, sizeof b, "library/bsb_%04d.ogg", id); if (auto d = LoadBuf(b)) bloodPour.push_back(Share(Normalize(LowPass(Fade(Cut(*d, 5), 0.3f, 1.5f), 2500), 0.35f))); }
        // air bubbling through blood in the cut windpipe
        for (auto& d : lb({ 1026, 1027, 1028, 1029 })) gurgle.push_back(Share(Normalize(LowPass(d, 2200), 0.4f)));
        // ---- Mortal Kombat style gore: every wet hit gets a deep body thump under it, tearing and bone on top, a spray
        // of blood after; pushed hot (a little saturation, everything levelled loud) like a fighting game's gore
        {
            std::vector<Buf> thumps; for (auto& d : heavy) thumps.push_back(Normalize(LowPass(Cut(d, 0.5f), 160), 1));
            for (auto& d : thumps) goreThump.push_back(Share(Normalize(d, 0.9f)));
            auto raw = [&](const BufSet& s) { std::vector<Buf> v; for (auto& b : s) v.push_back(*b); return v; };
            auto wet = raw(goreSplat), breaks = raw(wetBreak), deep = raw(boneBreak), tear = raw(fleshTear), squirt = raw(arterial);
            auto hot = [](Buf d, float drive, float peak) { return Share(Normalize(Drive(Normalize(d, 1), drive), peak)); };
            auto at = [](const std::vector<Buf>& v, size_t i) -> const Buf* { return v.empty() ? nullptr : &v[i % v.size()]; };
            for (size_t i = 0; i < 8 && !wet.empty(); i++) {   // big wet splats: squish + thump
                Buf d = MixAt(wet[i % wet.size()], at(thumps, i), 0.8f, 0.0f);
                mkSplat.push_back(hot(d, 1.12f, 0.92f));   // a touch of drive only: crisp, not crushed
            }
            for (size_t i = 0; i < 8 && !squirt.empty(); i++) {   // a heartbeat's gush: a jet, a wet squish behind it, a low pulse
                Buf d = MixAt(squirt[i % squirt.size()], at(wet, i + 3), 0.55f, 0.015f);
                d = MixAt(d, at(thumps, i + 1), 0.35f, 0.0f);
                mkGush.push_back(hot(d, 1.08f, 0.85f));
            }
            for (size_t i = 0; i < 6 && !breaks.empty(); i++) {   // the decapitation: crack of the spine, the neck tearing, a burst of blood
                Buf d = MixAt(at(thumps, i) ? *at(thumps, i) : breaks[0], &breaks[i % breaks.size()], 1.0f, 0.0f);
                if (auto x = at(deep, i)) d = MixAt(d, x, 0.8f, 0.01f);
                if (auto x = at(tear, i)) d = MixAt(d, x, 0.85f, 0.04f);
                if (auto x = at(wet, i + 1)) d = MixAt(d, x, 0.9f, 0.07f);
                if (auto x = at(squirt, i)) d = MixAt(d, x, 0.7f, 0.12f);
                mkDecap.push_back(hot(d, 1.2f, 0.95f));
            }
        }
        // walking in blood: the wet squelch of a foot in a thin pool (steps in mud, which is the same sound: a sole
        // in a sticky liquid), a splash with it in a deep one
        {
            std::vector<Buf> squelch = join(baked("mud"), lib({ "0495" }));
            for (auto& d : squelch) bloodStep.push_back(Share(Normalize(LowPass(d, 3800), 0.5f)));
            for (size_t i = 0; i < squelch.size() && !splashSmall.empty(); i++) bloodSplash.push_back(Share(Normalize(MixAt(LowPass(squelch[i], 3800), &splashSmall[i % splashSmall.size()], 0.6f, 0.01f), 0.65f)));
        }
        // stepping in liquid: a small splash, duller as the puddle is deeper; clotting blood pulls at the sole
        for (auto& d : splashSmall) liquidStep.push_back(Share(Normalize(LowPass(Cut(d, 0.6f), 3500), 0.45f)));
        for (auto& d : lb({ 1244, 1245, 1246 })) stickyStep.push_back(Share(Normalize(LowPass(Cut(d, 0.5f), 2500), 0.3f)));
    }

    // ---- swings: recorded whooshes, voiced by height ----
    std::vector<Buf> whooshes;
    for (int i = 1795; i <= 1802; i++) { char b[32]; std::snprintf(b, sizeof b, "bsb_%d.ogg", i); if (auto d = LoadBuf(b)) whooshes.push_back(Normalize(*d, 0.6f)); }
    auto swing = [&](float pitch, float gain, float cutLow) { BufSet s; for (auto& w : whooshes) s.push_back(Share(Normalize(HighPass(Repitch(w, pitch), cutLow), gain))); return s; };
    BufSet swingHigh = swing(1.45f, 0.45f, 600), swingHighHeavy = swing(1.2f, 0.55f, 400), swingMid = swing(1.0f, 0.5f, 200),
           swingLow = swing(0.78f, 0.55f, 60), swingOverhead = swing(0.62f, 0.65f, 40);
    for (int a = 1; a < AttackCount; a++) {
        const AttackData& d = Sim::Attack((AttackId)a);
        switch (d.height) {
            case Height::High: swingBy[a] = d.heavy ? swingHighHeavy : swingHigh; break;
            case Height::Mid: swingBy[a] = swingMid; break;
            case Height::Low: swingBy[a] = swingLow; break;
            default: swingBy[a] = swingOverhead; break;
        }
    }

    // ---- cloth, gongs, bells, interface ----
    if (auto d = LoadBuf("bsb_0013.ogg")) { auto parts = Split(*d); for (size_t k = 0; k < parts.size() && k < 6; k++) crouchRustle.push_back(Share(Normalize(LowPass(Fade(parts[k], 0.004f, 0.08f), 2800), 0.3f))); }
    auto gong = [&](const char* n, float len, float fadeOut, float peak) -> BufPtr { if (auto d = LoadBuf(n)) return Share(Normalize(Fade(Cut(*d, len), 0.002f, fadeOut), peak)); return nullptr; };
    bellRound = gong("bsb_1482.ogg", 7, 2.0f, 0.8f);
    bellFinal = gong("bsb_1483.ogg", 9, 3.0f, 0.9f);
    matchGong = gong("bsb_1484.ogg", 10, 3.5f, 0.9f);
    if (auto huge = LoadBuf("bsb_1485.ogg"); huge && !koHits.empty()) { Buf g = Fade(Cut(*huge, 9), 0.002f, 3.5f); ko = Share(Normalize(MixAt(koHits[0], &g, 0.55f, 0.04f), 1)); }
    bellDistant = gong("bsb_0830.ogg", 12, 4, 0.9f);
    for (const char* n : { "bsb_0429.ogg", "bsb_2477.ogg" }) if (auto d = LoadBuf(n)) { auto parts = Split(*d); for (size_t k = 0; k < parts.size() && k < 3; k++) owls.push_back(Share(Normalize(Fade(parts[k], 0.01f, 0.1f), 0.8f))); }
    if (auto d = LoadBuf("bsb_0321.ogg")) { auto parts = Split(*d); if (!parts.empty()) menuMove = Share(Normalize(Fade(Cut(parts[0], 0.15f), 0.001f, 0.03f), 0.4f)); }
    if (auto d = LoadBuf("bsb_0292.ogg")) {
        menuSelect = Share(Normalize(Fade(Cut(*d, 1.2f), 0.001f, 0.6f), 0.35f));
        refill = Share(Normalize(Repitch(Fade(Cut(*d, 1.0f), 0.001f, 0.5f), 1.5f), 0.25f));
    }

    // ---- courtyard ambience ----
    if (auto d = LoadBuf("bsb_0110.ogg")) nightBed = Share(Seamless(Cut(*d, 150), 3));
    if (auto d = LoadBuf("bsb_0908.ogg")) { Buf w = Seamless(*d, 3); windB = Share(Rotate(w, w.size() / 2)); wind = Share(std::move(w)); }
    if (auto d = LoadBuf("bsb_0424.ogg")) crickets = Share(Seamless(*d, 2));
    if (auto d = LoadBuf("bsb_0426.ogg")) cricketsB = Share(Seamless(*d, 2));
    if (auto d = LoadBuf("bsb_0988.ogg")) { Buf f = Seamless(*d, 2); fireB = Share(Rotate(f, f.size() / 3)); fireA = Share(std::move(f)); }

    // ---- stage background library (decoded only when chosen) ----
    backgrounds = {
        { "courtyard", "Courtyard at dusk", "Dusk falling over the countryside: wind in the grass, crickets, two crackling torches, owls, and a distant temple bell." },
        { "storm", "Thunderstorm", "Heavy rain and rolling thunder, with lightning flashes before each thunderclap.", 1, 0.7f, 1.5f, 9, 24, 30, 80 },
        { "forest", "Forest by day", "Birdsong and wind in the trees, with crows, a robin and an owl." },
        { "stream", "Mountain stream", "Water rushing over stones beside the fight, a robin now and then." },
        { "waterfall", "Waterfall", "A small waterfall close by, crows in the distance." },
        { "beach", "Beach", "Small waves breaking on the sand.", 0, 0.65f },
        { "harbor", "Fishing harbor", "Water lapping, boats and gulls, and a ship's horn far out.", 0, 0.6f, 1.3f, 25, 50, 40, 90 },
        { "city", "City street", "Traffic and passers-by, a dog barking down the street." },
        { "arena", "Arena crowd", "A crowd waiting around the ring. They applaud and blow air horns at knockouts.", 0, 0.6f, 1.1f, 20, 40, 8, 15 },
        { "market", "Market", "Stalls and chatter, and a rooster." },
        { "cave", "Cave", "Dripping water and echoes, with rattling chains and bats.", 0, 0.6f, 0.8f, 6, 16, 6, 20 },
        { "desert", "Desert heat", "Heat and stillness, a crow calling overhead." },
        { "swamp", "Swamp at night", "Frogs and toads singing around a pond." },
        { "factory", "Factory", "Machinery running, steam hisses and a work bell." },
        { "snow", "Snowy mountain", "Howling mountain wind and falling snow, sled dogs far off.", 2, 0.7f, 0.9f, 10, 25, 30, 70 },
        { "church", "Church square", "A quiet square, the church bell rings now and then.", 0, 0.6f, 1.2f, 30, 60, 30, 60 },
    };
    // the three fighting stages, built from the sound library
    SoundLibrary::Index(sfxRoot + "/library");
    auto stage = [&](const char* key, const char* name, const char* desc, const char* bed, const char* layer, std::vector<std::string> shots,
                     float shotMin, float shotMax, float nearD, float farD) {
        StageSound s; s.key = key; s.name = name; s.description = desc; s.libBed = bed; s.libLayer = layer; s.libShots = std::move(shots);
        s.bedGain = 0.6f; s.shotGain = 0.8f; s.shotMin = shotMin; s.shotMax = shotMax; s.shotNear = nearD; s.shotFar = farD;
        backgrounds.push_back(s);
    };
    stage("beach_sunrise", "Beach at sunrise", "Small waves breaking on the sand at dawn, gulls over the water, a ship's horn far out at sea.",
          "1046", "0267", { "2573:2.5:8", "0261", "1048" }, 12, 30, 20, 60);
    stage("temple", "Mountain temple", "A temple fountain trickling, wind in the trees, wind chimes, singing bowls and a gong in the halls.",
          "0913", "0904", { "2080", "2083", "2087", "1109:4:2", "2553", "1482" }, 9, 22, 10, 30);
    stage("clifftop", "Cliff top", "Strong mountain wind over the grass at the edge of a cliff, stones falling far below.",
          "0146", "0908", { "1022", "0152:4:3", "3203:4:3" }, 10, 25, 25, 80);

    {
        std::lock_guard<std::mutex> lk(cacheLock);
        cache.clear();   // raw decodes are no longer needed once the bank is built
    }
    loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

// ============================================================================ sound library
namespace {
    std::string libRoot;
    std::vector<SoundLibrary::Entry> libEntries;
    std::map<std::string, size_t> libById;
    std::mutex libLock;
    std::map<std::string, BufPtr> libMono;
    std::map<std::string, std::pair<BufPtr, BufPtr>> libStereo;
    std::string LibPath(const std::string& idOrFile) {
        auto it = libById.find(idOrFile);
        return libRoot + "/" + (it != libById.end() ? libEntries[it->second].file : idOrFile);
    }
}

bool SoundLibrary::Index(const std::string& dir) {
    libRoot = dir; libEntries.clear(); libById.clear();
    FILE* f = nullptr;
    if (fopen_s(&f, (dir + "/index.tsv").c_str(), "rb") != 0 || !f) return false;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        std::string s(line);
        if (s.size() >= 3 && (unsigned char)s[0] == 0xEF) s = s.substr(3);   // UTF-8 BOM
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        size_t a = s.find('\t'), b = a == std::string::npos ? a : s.find('\t', a + 1);
        if (b == std::string::npos) continue;
        Entry e{ s.substr(0, a), s.substr(a + 1, b - a - 1), s.substr(b + 1) };
        if (!fs::exists(dir + "/" + e.file)) continue;
        libById[e.id] = libEntries.size();
        libEntries.push_back(e);
    }
    fclose(f);
    // extra recordings from other free sources (see extra\CREDITS.tsv)
    if (fs::exists(dir + "/extra"))
        for (auto& p : fs::directory_iterator(dir + "/extra")) {
            auto ext = p.path().extension().string();
            if (ext != ".ogg" && ext != ".wav" && ext != ".mp3") continue;
            Entry e{ p.path().stem().string(), "extra/" + p.path().filename().string(), p.path().stem().string() };
            libById[e.id] = libEntries.size(); libEntries.push_back(e);
        }
    return !libEntries.empty();
}

const std::vector<SoundLibrary::Entry>& SoundLibrary::Entries() { return libEntries; }

std::string SoundLibrary::Title(const std::string& id) {
    auto it = libById.find(id);
    return it == libById.end() ? id : libEntries[it->second].title;
}

BufPtr SoundLibrary::Mono(const std::string& id) {
    { std::lock_guard<std::mutex> lk(libLock); auto it = libMono.find(id); if (it != libMono.end()) return it->second; }
    Buf b;
    BufPtr p = DecodeFile(LibPath(id), 1, b) ? Share(b) : nullptr;
    std::lock_guard<std::mutex> lk(libLock);
    return libMono[id] = p;
}

bool SoundLibrary::Stereo(const std::string& id, BufPtr& l, BufPtr& r) {
    {
        std::lock_guard<std::mutex> lk(libLock);
        auto it = libStereo.find(id);
        if (it != libStereo.end()) { l = it->second.first; r = it->second.second; return l != nullptr; }
    }
    Buf inter;
    if (!DecodeFile(LibPath(id), 2, inter)) { l = r = nullptr; return false; }
    Buf a(inter.size() / 2), b(inter.size() / 2);
    for (size_t i = 0; i < a.size(); i++) { a[i] = inter[i * 2]; b[i] = inter[i * 2 + 1]; }
    l = Share(a); r = Share(b);
    std::lock_guard<std::mutex> lk(libLock);
    libStereo[id] = { l, r };
    return true;
}

BufSet SoundLibrary::Shots(const std::string& spec) {
    BufSet out;
    size_t c1 = spec.find(':');
    if (c1 == std::string::npos) { if (auto b = Mono(spec)) out.push_back(b); return out; }
    std::string id = spec.substr(0, c1);
    size_t c2 = spec.find(':', c1 + 1);
    float seconds = (float)atof(spec.substr(c1 + 1, c2 - c1 - 1).c_str());
    int count = c2 == std::string::npos ? 4 : atoi(spec.substr(c2 + 1).c_str());
    BufPtr src = Mono(id);
    if (!src || src->empty()) return out;
    // the loudest moments: RMS per 50 ms, take peaks at least one slice apart
    const Buf& d = *src;
    size_t win = Rate / 20, len = (size_t)(seconds * Rate);
    std::vector<std::pair<float, size_t>> e;
    for (size_t i = 0; i + win < d.size(); i += win) { double s = 0; for (size_t k = i; k < i + win; k++) s += d[k] * d[k]; e.push_back({ (float)s, i }); }
    std::sort(e.begin(), e.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<size_t> starts;
    for (auto& [en, pos] : e) {
        size_t st = pos > (size_t)(Rate * 0.25f) ? pos - (size_t)(Rate * 0.25f) : 0;
        bool apart = true;
        for (size_t s0 : starts) if ((st > s0 ? st - s0 : s0 - st) < len) { apart = false; break; }
        if (apart) starts.push_back(st);
        if ((int)starts.size() >= count) break;
    }
    for (size_t st : starts) {
        size_t en = std::min(d.size(), st + len);
        if (en <= st + Rate / 10) continue;
        Buf seg(d.begin() + st, d.begin() + en);
        size_t fade = std::min(seg.size() / 4, (size_t)(Rate / 25));
        for (size_t i = 0; i < fade; i++) { float g = (float)i / fade; seg[i] *= g; seg[seg.size() - 1 - i] *= g; }
        out.push_back(Share(seg));
    }
    return out;
}

void Sfx::LoadBackground(StageSound& s) {
    if (s.loaded || s.key == "courtyard") { s.loaded = true; return; }
    Buf inter;
    // a seamless loop (up to 90 s, crossfaded end into start), from the stage file or the sound library
    auto loopBed = [&](const std::string& path, BufPtr& outL, BufPtr& outR) {
        if (!DecodeFile(path, 2, inter)) return;
        size_t frames = std::min(inter.size() / 2, (size_t)(90 * Rate));
        Buf l(frames), r(frames);
        for (size_t i = 0; i < frames; i++) { l[i] = inter[i * 2]; r[i] = inter[i * 2 + 1]; }
        // if the source was mono both channels match: offset the right one in time for width
        bool mono = true; for (size_t i = 0; i < frames && mono; i += 997) mono = l[i] == r[i];
        if (mono) r = Rotate(l, l.size() / 2);
        size_t xf = std::min(frames / 3, (size_t)(3 * Rate)), n = frames - xf;
        Buf lo(l.begin(), l.begin() + n), ro(r.begin(), r.begin() + n);
        for (size_t i = 0; i < xf; i++) { float t = (float)i / xf, a = std::sqrt(t), b = std::sqrt(1 - t); lo[i] = l[i] * a + l[n + i] * b; ro[i] = r[i] * a + r[n + i] * b; }
        float pk = std::max(Peak(lo), Peak(ro));
        if (pk > 0) { float g = 0.7f / pk; for (size_t i = 0; i < n; i++) { lo[i] *= g; ro[i] *= g; } }
        outL = Share(std::move(lo)); outR = Share(std::move(ro));
    };
    std::string bed = sfxRoot + "/amb_" + s.key + "_bed.ogg";
    if (fs::exists(bed)) loopBed(bed, s.l, s.r);
    else if (!s.libBed.empty()) loopBed(LibPath(s.libBed), s.l, s.r);
    if (!s.libLayer.empty()) loopBed(LibPath(s.libLayer), s.layerL, s.layerR);
    s.shots.clear();
    for (int i = 1;; i++) {
        Buf d;
        if (!DecodeFile(sfxRoot + "/amb_" + s.key + "_shot_" + std::to_string(i) + ".ogg", 1, d)) break;
        s.shots.push_back(Share(Normalize(Fade(Cut(TrimSilence(d), 12), 0.005f, 1.5f), 0.9f)));
    }
    for (auto& spec : s.libShots)
        for (auto& b : SoundLibrary::Shots(spec)) s.shots.push_back(Share(Normalize(Fade(Cut(*b, 12), 0.005f, 1.0f), 0.9f)));
    s.loaded = true;
}

void Sfx::UnloadBackground(StageSound& s) {
    if (s.key == "courtyard") return;
    s.l.reset(); s.r.reset(); s.layerL.reset(); s.layerR.reset(); s.shots.clear(); s.loaded = false;   // voices keep their own references until they stop
}

// ============================================================================ game config
static std::string Trim(std::string s) {
    while (!s.empty() && (unsigned char)s.back() <= ' ') s.pop_back();
    size_t a = 0; while (a < s.size() && (unsigned char)s[a] <= ' ') a++;
    s = s.substr(a);
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s = s.substr(3);   // UTF-8 BOM
    return s;
}

GameConfig GameConfig::Load(const std::string& iniPath) {
    GameConfig c;
    FILE* f = nullptr;
    if (fopen_s(&f, iniPath.c_str(), "rb") != 0 || !f) return c;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        std::string l = Trim(line);
        if (l.empty() || l[0] == ';' || l[0] == '#') continue;
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string k = Trim(l.substr(0, eq)), v = Trim(l.substr(eq + 1));
        if (k == "name" && !v.empty()) c.name = v;
    }
    fclose(f);
    return c;
}

// ============================================================================ announcer
namespace {
    struct Line { BufPtr l, r; float seconds = 0; };
    std::map<std::string, Line> lines;

    Buf Compress(const Buf& d, float thresholdDb, float ratio, float attackMs, float releaseMs) {
        Buf o(d.size());
        float th = std::pow(10.0f, thresholdDb / 20), a = std::exp(-1.0f / (attackMs * 0.001f * Rate)), r = std::exp(-1.0f / (releaseMs * 0.001f * Rate)), env = 0;
        for (size_t i = 0; i < d.size(); i++) {
            float x = std::fabs(d[i]);
            env = x > env ? a * env + (1 - a) * x : r * env + (1 - r) * x;
            float g = env > th ? std::pow(env / th, 1.0f / ratio - 1.0f) : 1.0f;
            o[i] = d[i] * g;
        }
        return o;
    }

    struct HallComb {
        std::vector<float> buf; size_t i = 0; float fb = 0.8f, damp = 0.3f, store = 0;
        float Run(float x) { float y = buf[i]; store = y * (1 - damp) + store * damp; buf[i] = x + store * fb; if (++i == buf.size()) i = 0; return y; }
    };
    struct HallAllPass {
        std::vector<float> buf; size_t i = 0;
        float Run(float x) { float b = buf[i]; buf[i] = x + b * 0.5f; if (++i == buf.size()) i = 0; return b - x; }
    };

    // Freeverb-style hall sized like an arena; rt60 = seconds for the tail to fall 60 dB.
    Buf HallChannel(const Buf& in, float rt60, int spread, float size) {
        static const int combLen[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
        static const int apLen[4] = { 556, 441, 341, 225 };
        HallComb c[8]; HallAllPass ap[4];
        for (int k = 0; k < 8; k++) {
            size_t n = (size_t)((combLen[k] + spread) * size * Rate / 44100.0f);
            c[k].buf.assign(n, 0); c[k].fb = std::pow(10.0f, -3.0f * n / (rt60 * Rate)); c[k].damp = 0.35f;
        }
        for (int k = 0; k < 4; k++) ap[k].buf.assign((size_t)((apLen[k] + spread) * Rate / 44100.0f), 0);
        Buf o(in.size());
        for (size_t i = 0; i < in.size(); i++) {
            float s = 0; for (auto& cb : c) s += cb.Run(in[i] * 0.015f);
            for (auto& a : ap) s = a.Run(s);
            o[i] = s;
        }
        return o;
    }

    // Studio voice -> stadium PA: tighten, compress, warm it up, then put it in a big room.
    Line ArenaLine(const Buf& dry, bool bigEcho) {
        Buf v = HighPass(dry, 70);
        {   // "big voice" EQ: chest weight below 160 Hz and bite around 2-5 kHz
            Buf lows = LowPass(v, 160), pres = HighPass(LowPass(v, 5000), 2000);
            for (size_t i = 0; i < v.size(); i++) v[i] += lows[i] * 0.6f + pres[i] * 0.45f;
        }
        v = Compress(Normalize(v, 0.9f), -22, 4, 2, 140);
        v = Normalize(Drive(Normalize(v, 0.9f), 1.6f), 0.9f);
        float tail = bigEcho ? 3.2f : 1.6f;
        size_t n = v.size() + (size_t)(tail * Rate);
        Buf src(n, 0); std::copy(v.begin(), v.end(), src.begin());
        Buf send = LowPass(HighPass(src, 200), 4500);
        Buf hallL = HallChannel(send, bigEcho ? 2.6f : 1.8f, 0, 1.7f), hallR = HallChannel(send, bigEcho ? 2.6f : 1.8f, 23, 1.7f);
        // early reflections off the stands, alternating sides
        const float taps[6][3] = { {0.019f, 0.30f, 0}, {0.027f, 0.26f, 1}, {0.043f, 0.20f, 0}, {0.061f, 0.17f, 1}, {0.089f, 0.12f, 0}, {0.113f, 0.09f, 1} };
        for (auto& t : taps) {
            Buf& side = t[2] == 0 ? hallL : hallR; size_t off = (size_t)(t[0] * Rate);
            for (size_t i = 0; i + off < n; i++) side[i + off] += send[i] * t[1];
        }
        if (bigEcho) {   // the name bouncing back off the far end of the arena
            Buf distant = LowPass(send, 2800);
            const float echoes[3][3] = { {0.34f, 0.30f, 1}, {0.68f, 0.15f, 0}, {1.02f, 0.07f, 1} };
            for (auto& e : echoes) {
                Buf& side = e[2] == 0 ? hallL : hallR; size_t off = (size_t)(e[0] * Rate);
                for (size_t i = 0; i + off < n; i++) side[i + off] += distant[i] * e[1];
            }
        }
        float wet = bigEcho ? 0.55f : 0.42f;
        for (size_t i = 0; i < n; i++) { hallL[i] = src[i] + hallL[i] * wet; hallR[i] = src[i] + hallR[i] * wet; }
        float pk = std::max(Peak(hallL), Peak(hallR));
        if (pk > 0) { float g = 0.95f / pk; for (size_t i = 0; i < n; i++) { hallL[i] *= g; hallR[i] *= g; } }
        Line out; out.seconds = (float)dry.size() / Rate; out.l = Share(std::move(hallL)); out.r = Share(std::move(hallR));
        return out;
    }
}

bool Announcer::stale = false;
int Announcer::lineCount = 0;

bool Announcer::Load(const std::string& dir, const std::string& gameName) {
    lines.clear(); lineCount = 0; stale = false;
    if (!fs::exists(dir)) return false;
    for (auto& e : fs::directory_iterator(dir)) {
        if (!e.is_regular_file() || e.path().extension() != ".wav") continue;
        Buf d;
        if (!DecodeFile(e.path().string(), 1, d)) continue;
        std::string key = e.path().stem().string();
        lines[key] = ArenaLine(TrimSilence(d), key == "title" || key == "welcome");
        lineCount++;
    }
    std::string recordedFor;
    FILE* f = nullptr;
    if (fopen_s(&f, (dir + "/name.txt").c_str(), "rb") == 0 && f) { char b[512] = {}; fgets(b, sizeof b, f); recordedFor = Trim(b); fclose(f); }
    stale = recordedFor != gameName;
    return lineCount > 0;
}

bool Announcer::Has(const std::string& key) { return lines.count(key) != 0; }
float Announcer::Seconds(const std::string& key) { auto it = lines.find(key); return it == lines.end() ? 0 : it->second.seconds; }
int Announcer::Say(const std::string& key, float gain) {
    auto it = lines.find(key);
    if (it == lines.end()) return 0;
    return AudioEngine::PlayStereo(it->second.l, it->second.r, gain, false, 0, 0, false);
}

bool Announcer::WritePreview(const std::string& path) {
    // the start-screen sequence as one stereo WAV: name, welcome, press start
    const std::pair<const char*, float> seq[] = { { "title", 0.7f }, { "welcome", 1.0f }, { "press_start", 1.0f } };
    std::vector<float> l, r; size_t at = (size_t)(0.3f * Rate);
    for (auto& [key, gain] : seq) {
        auto it = lines.find(key); if (it == lines.end()) return false;
        const Buf& a = *it->second.l; const Buf& b = *it->second.r;
        if (l.size() < at + a.size()) { l.resize(at + a.size(), 0); r.resize(at + a.size(), 0); }
        for (size_t i = 0; i < a.size(); i++) { l[at + i] += a[i] * gain; r[at + i] += b[i] * gain; }
        at += (size_t)((it->second.seconds + (std::string(key) == "title" ? 1.4f : 0.6f)) * Rate);
    }
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
    uint32_t frames = (uint32_t)l.size(), dataBytes = frames * 4, riff = 36 + dataBytes, fmtLen = 16, rate = Rate, byteRate = Rate * 4;
    uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fmtLen, 4, 1, f);
    fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&byteRate, 4, 1, f); fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&dataBytes, 4, 1, f);
    for (uint32_t i = 0; i < frames; i++) {
        int16_t s[2] = { (int16_t)std::clamp(l[i] * 32767.0f, -32767.0f, 32767.0f), (int16_t)std::clamp(r[i] * 32767.0f, -32767.0f, 32767.0f) };
        fwrite(s, 2, 2, f);
    }
    fclose(f);
    return true;
}

void TitleAnnouncer::Begin() { step = 0; wait = 0.8f; voice = 0; }
void TitleAnnouncer::Stop() { if (voice) AudioEngine::FadeVoice(voice, 0, 0.25f); step = -1; }
void TitleAnnouncer::Tick(float dt) {
    if (step < 0) return;
    wait -= dt;
    if (wait > 0) return;
    switch (step) {
    case 0: voice = Announcer::Say("title", 0.7f); wait = Announcer::Seconds("title") + 1.4f; step = 1; break;
    case 1: voice = Announcer::Say("welcome"); wait = Announcer::Seconds("welcome") + 0.6f; step = 2; break;
    case 2: voice = Announcer::Say("press_start"); wait = Announcer::Seconds("press_start") + repeatSeconds; step = 3; break;
    default: step = 2; wait = 0; break;   // keep reminding: "Press start!"
    }
}

} // namespace ic
