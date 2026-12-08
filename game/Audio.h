// Iron Court - audio (C++ port of Audio.cs / Backgrounds.cs).
// Custom stereo mixer, running on miniaudio's device thread:
//  - plain equal-power left/right panning from the listener's angle to each source (no HRTF or head filtering)
//  - distance attenuation, travel delay, air absorption, floor reflection, the stage reverb, and a peak limiter
//  - 4-point Hermite resampling so pitch variation stays clean
// Every sound is a real recording loaded from the sfx folder next to the game.
#pragma once
#include "Sim.h"
#include "Acoustics.h"
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace ic {

using Buf = std::vector<float>;
using BufPtr = std::shared_ptr<const Buf>;
using BufSet = std::vector<BufPtr>;

class AudioEngine {
public:
    static constexpr int Rate = 48000;
    static bool Start();
    static void Stop();

    /// One-shot or loop. Spatial sounds: x along the stage, z away from the camera (0 = fight plane),
    /// y height above the floor, all in metres. They are rendered physically: travel time at the speed
    /// of sound (Doppler when moving), 1/r spreading, air absorption, a floor reflection off the real
    /// surface material, stereo panning, and the stage's ray-traced reverb.
    /// LoadHrtf is kept for the acoustics test only; the game no longer uses HRTFs.
    /// spatial=false uses fixedPan (-1..1), for menus.
    static int Play(const BufPtr& data, float gain = 1, float pitch = 1, bool spatial = false, float x = 0, float z = 0,
                    float send = 0.2f, bool loop = false, float fixedPan = 0, float fadeIn = 0, bool ambience = false, float y = 1.0f);
    static bool LoadHrtf(const std::string& kemarDir);
    /// Ray traces the stage's acoustics (takes a moment) and switches the reverb to it.
    static void SetSpace(const std::string& stageKey);
    static const RoomIR& CurrentRoom();
    static const AcousticSpace& CurrentSpace();
    /// Mixes without a sound device (tests and previews). Only when Start() was not called.
    static void RenderOffline(float* stereoOut, int frames);
    static bool WriteWav(const std::string& path, const std::vector<float>& stereo);
    /// A stereo recording played as-is (background beds).
    static int PlayStereo(const BufPtr& left, const BufPtr& right, float gain, bool loop, float fadeIn = 0, float send = 0, bool ambience = true);
    static void FadeVoice(int id, float target, float seconds);
    static void FadeEffects(float seconds);     // fade out every effect still sounding (scene change); ambience stays
    // health of the mix: voices now and at most, effects stolen by the voice cap, the deepest limiter gain reduction
    static int ActiveVoices(); static int PeakVoices(); static int StolenVoices(); static float MinLimiterGain(); static void ResetStats();
    static void StopVoice(int id);

    static std::atomic<float> listenerX;
    static std::atomic<float> masterVolume;
    static std::atomic<float> effectsVolume;    // fight sounds (menu adjustable)
    static std::atomic<float> ambienceVolume;   // backgrounds
};

struct StageSound {
    std::string key, name, description;
    int weather = 0;            // 0 none, 1 rain, 2 snow
    float bedGain = 0.6f, shotGain = 0.9f, shotMin = 10, shotMax = 25, shotNear = 12, shotFar = 35;
    // from the sound library (ids from assets\sfx\library\index.tsv): a stereo bed, a second stereo layer,
    // and one-shots ("id" for the whole recording, "id:seconds:count" for the loudest moments cut out of it)
    std::string libBed, libLayer;
    std::vector<std::string> libShots;
    float layerGain = 0.35f;
    BufPtr l, r, layerL, layerR;
    BufSet shots;
    bool loaded = false;
};

// The whole downloaded recording library (assets\sfx\library: BigSoundBank's ~3,600 CC0 recordings plus
// extra\ files), indexed by id and title and decoded only when something asks for it.
class SoundLibrary {
public:
    struct Entry { std::string id, file, title; };
    static bool Index(const std::string& libDir);
    static const std::vector<Entry>& Entries();
    static BufPtr Mono(const std::string& idOrFile);
    static bool Stereo(const std::string& idOrFile, BufPtr& l, BufPtr& r);
    // "id" -> the recording; "id:seconds:count" -> its loudest moments, each faded in and out
    static BufSet Shots(const std::string& spec);
    static std::string Title(const std::string& id);
};

class Sfx {
public:
    static bool Build(const std::string& sfxDir);
    static BufPtr Pick(const BufSet& set);
    static float Vary(float amount);

    static constexpr int AttackCount = (int)AttackId::Count;
    static constexpr int SurfaceCount = (int)Surface::Count;
    static BufSet hit[AttackCount], blockBy[AttackCount], crouchBlockBy[AttackCount], swingBy[AttackCount];
    static BufSet step[SurfaceCount], landOn[SurfaceCount], fallOn[SurfaceCount];
    // footwear: what each fighter wears changes the steps on hard floors (and in water); on grass, sand, snow,
    // gravel, dirt and mud the ground itself makes most of the sound whatever is on the foot
    enum Footwear { Barefoot, Sneakers, Shoes, Boots, Heels, Slippers, FootwearCount };
    static const char* FootwearName(int w);
    static const char* FootwearInfo(int w);
    static BufSet wearStep[FootwearCount][SurfaceCount], wearLand[FootwearCount][SurfaceCount];
    static const BufSet& Steps(int wear, int s) { return wearStep[wear][s].empty() ? step[s] : wearStep[wear][s]; }
    static const BufSet& Lands(int wear, int s) { return wearLand[wear][s].empty() ? landOn[s] : wearLand[wear][s]; }
    // raising the guard: sleeves and skin brushing as the forearms come up (high) or the body drops behind them (low)
    static BufSet guardHigh, guardLow;
    // each fighter's own voice (one performer per fighter): effort on a strike, a bigger effort on heavy moves,
    // pain when hit, worse pain on heavy hits, a jump effort, and a knockout groan
    enum VoiceKind { VoEffort, VoHeavy, VoPain, VoBigPain, VoJump, VoKO, VoiceKinds };
    static BufSet voice[2][VoiceKinds];
    // blood landing: small drops and larger splats per surface, on skin; gore for the dismemberment test
    static BufSet bloodDrop[SurfaceCount], bloodSplat[SurfaceCount], bloodOnBody;
    static BufSet boneBreak, wetBreak, fleshTear, goreSplat, arterial, bloodPour, gurgle;
    // stepping in liquid on the floor (a wet splash, or the sticky pull of clotting blood); each fighter's breathing,
    // one breath at a time (faster and louder as they tire); cloth moving with the body
    static BufSet liquidStep, stickyStep, breath[2], clothMove;
    // gore in the style of Mortal Kombat: layered and heavy (a deep thump under every wet hit, bone and tearing flesh,
    // a spray of blood), for the decapitation, each arterial spurt and big splats
    static BufSet mkDecap, mkGush, mkSplat, goreThump;   // goreThump: the deep body thump under wet gore (layered at play time)
    // walking in blood: a wet squelch, a splash in a deep pool
    static BufSet bloodStep, bloodSplash;
    static BufSet crouchRustle, owls;
    static BufPtr ko, bellRound, bellFinal, matchGong, bellDistant, menuMove, menuSelect, refill;
    static BufPtr nightBed, wind, windB, crickets, cricketsB, fireA, fireB;
    static bool boneCrunch;
    static void SetBoneCrunch(bool on);
    static int loadedFiles;
    static double loadMs;

    static std::vector<StageSound> backgrounds;
    static void LoadBackground(StageSound& s);
    static void UnloadBackground(StageSound& s);
    static const char* Credits();
};

// Settings you may want to change without recompiling (assets\game.ini).
struct GameConfig {
    std::string name = "Iron Court";            // shown on the title screen and spoken by the announcer
    static GameConfig Load(const std::string& iniPath);
};

// Announcer lines are WAV files in assets\announcer (one per line, e.g. welcome.wav, round_1.wav),
// generated by the AI voice model in tools\make_ai_announcer.ps1. On load each line gets an arena treatment: compression,
// warm saturation, early reflections off the stands and a stereo hall tail (plus a long echo on
// the title lines).
class Announcer {
public:
    static bool Load(const std::string& dir, const std::string& gameName);
    static bool Has(const std::string& key);
    static float Seconds(const std::string& key);   // length of the dry line (0 if missing)
    static int Say(const std::string& key, float gain = 0.6f);
    static bool WritePreview(const std::string& path);   // the start-screen sequence as a WAV to listen to
    static bool stale;        // recorded for a different game name: run tools\make_ai_announcer.ps1 again
    static int lineCount;
};

// Start screen: "Welcome to <name>!" then "<name>!" then "Press start!", repeated while nobody presses anything.
class TitleAnnouncer {
public:
    void Begin();
    void Tick(float dt);      // once per frame
    void Stop();              // start was pressed
    float repeatSeconds = 12;
    int step = 0;             // 0 idle, 1 welcome, 2 name, 3 press start, 4 waiting to repeat
private:
    float wait = 0;
    int voice = 0;
};

} // namespace ic
