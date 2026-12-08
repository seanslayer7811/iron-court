// Iron Court - the playable game: start screen, menus, versus, training, sound test.
// Every menu speaks through NVDA (or the Windows voice) with its position, and works with
// keyboard and any controller. Ported from the C# alpha 0.9, now on the C++ engine:
// deterministic Sim, physical acoustics, Jolt active ragdolls, anatomy and blood.
#include "raylib.h"
#include "View.h"
#include "../Audio.h"
#include "../Cpu.h"
#include "../FightFx.h"
#include "../Sim.h"
#include "../Speech.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace ic;

namespace {

enum class Mode { Start, Title, Controls, Fight, Paused, SoundTest };
enum class Dummy { Stand, Crouch, Block, CrouchBlock, SmartBlock, Jump, AttackHigh, AttackMid, AttackLow, AttackOverhead, AttackMixed, FightBack, Count };

const char* kDifficulty[] = { "Easy", "Normal", "Hard" };
const char* kDummyNames[] = { "Stand still", "Crouch", "Standing block", "Crouching block", "Block correctly", "Jump",
                              "Attack high", "Attack mid", "Attack low", "Attack overhead", "Attack mixed heights", "Fight back" };
const Look kLooks[2] = {
    { "KAITO", { 176, 28, 34, 255 }, { 120, 18, 24, 255 }, { 226, 176, 136, 255 }, { 28, 22, 20, 255 }, { 235, 235, 235, 255 }, { 235, 230, 220, 255 }, { 30, 28, 28, 255 } },
    { "VEX",   { 34, 72, 170, 255 }, { 22, 46, 116, 255 }, { 180, 124, 92, 255 }, { 210, 205, 200, 255 }, { 230, 180, 50, 255 }, { 30, 30, 34, 255 }, { 30, 28, 28, 255 } },
};
const float kStepGain[] = { 0.65f, 0.7f, 0.75f, 0.8f, 0.7f, 0.8f, 0.75f, 0.7f, 0.7f, 0.8f, 0.7f };

std::string Cap(std::string s) { if (!s.empty()) s[0] = (char)toupper((unsigned char)s[0]); return s; }
std::string ItemText(const std::vector<std::string>& items, int i) { return items[i] + ", " + std::to_string(i + 1) + " of " + std::to_string(items.size()); }
float M(int u) { return u * 0.001f; }
float Pitch(int who) { return who == 0 ? 0.95f : 1.05f; }
// footsteps stay close to the recording: a hint of each fighter's weight and a little randomness, never slowed down
float StepPitch(int who) { return (who == 0 ? 0.98f : 1.02f) * Sfx::Vary(0.015f); }
// real steps differ in loudness (about +-2 dB) with weight and how the foot meets the ground
float StepLevel() { return Sfx::Vary(0.22f); }

// ---------------------------------------------------------------------------------------- input
bool Down(std::initializer_list<int> keys) { for (int k : keys) if (IsKeyDown(k)) return true; return false; }
bool Pressed(std::initializer_list<int> keys) { for (int k : keys) if (IsKeyPressed(k)) return true; return false; }
bool PressedRep(std::initializer_list<int> keys) { for (int k : keys) if (IsKeyPressed(k) || IsKeyPressedRepeat(k)) return true; return false; }
bool AnyPadPressed(int b) { for (int i = 0; i < 4; i++) if (IsGamepadAvailable(i) && IsGamepadButtonPressed(i, b)) return true; return false; }

// keyboard: P1 W A S D + J I K L (a diamond like controller face buttons), Space / O block;
// P2 arrows + numpad 4 8 2 6 (or Delete Home End PageDown), numpad 0 / right Shift / right Ctrl block
Buttons Keys(int set, bool fresh) {
    Buttons b = 0;
    auto A = [&](std::initializer_list<int> k) { return Down(k) || (fresh && Pressed(k)); };
    if (set == 0) {
        if (Down({ KEY_A })) b |= BtnLeft; if (Down({ KEY_D })) b |= BtnRight; if (Down({ KEY_W })) b |= BtnUp; if (Down({ KEY_S })) b |= BtnDown;
        if (A({ KEY_J })) b |= BtnFrontPunch; if (A({ KEY_I })) b |= BtnBackPunch; if (A({ KEY_K })) b |= BtnFrontKick; if (A({ KEY_L })) b |= BtnBackKick;
        if (Down({ KEY_SPACE, KEY_O })) b |= BtnBlock;
    } else {
        if (Down({ KEY_LEFT })) b |= BtnLeft; if (Down({ KEY_RIGHT })) b |= BtnRight; if (Down({ KEY_UP })) b |= BtnUp; if (Down({ KEY_DOWN })) b |= BtnDown;
        if (A({ KEY_KP_4, KEY_DELETE })) b |= BtnFrontPunch; if (A({ KEY_KP_8, KEY_HOME })) b |= BtnBackPunch;
        if (A({ KEY_KP_2, KEY_END })) b |= BtnFrontKick; if (A({ KEY_KP_6, KEY_PAGE_DOWN })) b |= BtnBackKick;
        if (Down({ KEY_KP_0, KEY_RIGHT_SHIFT, KEY_RIGHT_CONTROL })) b |= BtnBlock;
    }
    return b;
}

// controller, Mortal Kombat layout: Square/X front punch, Triangle/Y back punch, Cross/A front kick,
// Circle/B back kick, hold R2/RT to block; stick or d-pad to move
Buttons Pad(int pad, bool fresh) {
    if (!IsGamepadAvailable(pad)) return 0;
    Buttons b = 0;
    float ax = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_X), ay = GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_Y);
    auto Held = [&](int x) { return IsGamepadButtonDown(pad, x); };
    auto D = [&](int x) { return IsGamepadButtonDown(pad, x) || (fresh && IsGamepadButtonPressed(pad, x)); };
    if (Held(GAMEPAD_BUTTON_LEFT_FACE_LEFT) || ax < -0.45f) b |= BtnLeft;
    if (Held(GAMEPAD_BUTTON_LEFT_FACE_RIGHT) || ax > 0.45f) b |= BtnRight;
    if (Held(GAMEPAD_BUTTON_LEFT_FACE_UP) || ay < -0.72f) b |= BtnUp;
    if (Held(GAMEPAD_BUTTON_LEFT_FACE_DOWN) || ay > 0.72f) b |= BtnDown;
    if (D(GAMEPAD_BUTTON_RIGHT_FACE_LEFT)) b |= BtnFrontPunch;
    if (D(GAMEPAD_BUTTON_RIGHT_FACE_UP)) b |= BtnBackPunch;
    if (D(GAMEPAD_BUTTON_RIGHT_FACE_DOWN)) b |= BtnFrontKick;
    if (D(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT)) b |= BtnBackKick;
    if (Held(GAMEPAD_BUTTON_RIGHT_TRIGGER_2) || GetGamepadAxisMovement(pad, GAMEPAD_AXIS_RIGHT_TRIGGER) > 0.2f) b |= BtnBlock;
    return b;
}
Buttons AnyPad(bool fresh) { Buttons b = 0; for (int i = 0; i < 4; i++) b |= Pad(i, fresh); return b; }

bool padUp, padDown, padLeft, padRight;
float holdTime[4], nextRepeat[4] = { 0.45f, 0.45f, 0.45f, 0.45f };
void UpdatePadNav(float dt) {
    bool held[4] = {};
    for (int i = 0; i < 4; i++) {
        if (!IsGamepadAvailable(i)) continue;
        float ax = GetGamepadAxisMovement(i, GAMEPAD_AXIS_LEFT_X), ay = GetGamepadAxisMovement(i, GAMEPAD_AXIS_LEFT_Y);
        held[0] |= IsGamepadButtonDown(i, GAMEPAD_BUTTON_LEFT_FACE_UP) || ay < -0.6f;
        held[1] |= IsGamepadButtonDown(i, GAMEPAD_BUTTON_LEFT_FACE_DOWN) || ay > 0.6f;
        held[2] |= IsGamepadButtonDown(i, GAMEPAD_BUTTON_LEFT_FACE_LEFT) || ax < -0.6f;
        held[3] |= IsGamepadButtonDown(i, GAMEPAD_BUTTON_LEFT_FACE_RIGHT) || ax > 0.6f;
    }
    bool fire[4] = {};
    for (int d = 0; d < 4; d++) {
        if (!held[d]) { holdTime[d] = 0; nextRepeat[d] = 0.45f; continue; }
        if (holdTime[d] == 0) fire[d] = true;
        holdTime[d] += dt;
        if (holdTime[d] >= nextRepeat[d]) { fire[d] = true; nextRepeat[d] += 0.13f; }
    }
    padUp = fire[0] && !held[1]; padDown = fire[1] && !held[0]; padLeft = fire[2] && !held[3]; padRight = fire[3] && !held[2];
}
bool MenuUp() { return PressedRep({ KEY_UP, KEY_W }) || padUp; }
bool MenuDown() { return PressedRep({ KEY_DOWN, KEY_S }) || padDown; }
bool MenuLeft() { return Pressed({ KEY_LEFT, KEY_A }) || padLeft; }
bool MenuRight() { return Pressed({ KEY_RIGHT, KEY_D }) || padRight; }
bool MenuOk() { return Pressed({ KEY_ENTER, KEY_KP_ENTER, KEY_SPACE }) || AnyPadPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN); }
bool MenuBack() { return Pressed({ KEY_ESCAPE, KEY_BACKSPACE }) || AnyPadPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT); }
bool PauseKey() { return Pressed({ KEY_ESCAPE, KEY_P }) || AnyPadPressed(GAMEPAD_BUTTON_MIDDLE_RIGHT); }
bool InfoKey() { return Pressed({ KEY_F2, KEY_TAB }) || AnyPadPressed(GAMEPAD_BUTTON_MIDDLE_LEFT); }
bool StartKey() { return Pressed({ KEY_ENTER, KEY_KP_ENTER, KEY_SPACE }) || AnyPadPressed(GAMEPAD_BUTTON_MIDDLE_RIGHT) || AnyPadPressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN); }

std::string InjuryName(Tissue t, Injury::Type type) {
    if (type == Injury::Concussion) return "CONCUSSION";
    if (type == Injury::Fracture) {
        switch (t) {
        case Tissue::NasalBone: return "BROKEN NOSE"; case Tissue::Jaw: return "BROKEN JAW"; case Tissue::Maxilla: return "BROKEN UPPER JAW";
        case Tissue::Cheekbone: return "FRACTURED CHEEKBONE"; case Tissue::Skull: return "SKULL FRACTURE"; case Tissue::Rib: return "CRACKED RIB";
        case Tissue::Sternum: return "BROKEN STERNUM"; case Tissue::Clavicle: return "BROKEN COLLARBONE"; case Tissue::Forearm: return "BROKEN FOREARM";
        case Tissue::Tibia: case Tissue::Fibula: return "BROKEN SHIN"; case Tissue::Femur: return "BROKEN THIGH"; case Tissue::Humerus: return "BROKEN ARM";
        default: return "FRACTURE";
        }
    }
    if (type == Injury::Laceration) return t == Tissue::Liver ? "LACERATED LIVER" : t == Tissue::Spleen ? "RUPTURED SPLEEN" : "KIDNEY INJURY";
    if (type == Injury::Contusion) {
        if (t == Tissue::Liver) return "LIVER SHOT"; if (t == Tissue::Stomach) return "WINDED"; if (t == Tissue::Eye) return "BLACK EYE";
        if (t == Tissue::Lung) return "BRUISED LUNG"; if (t == Tissue::Kidney) return "KIDNEY SHOT";
    }
    return "";
}

// ======================================================================================== game
class Game {
public:
    int Run(int argc, char** argv);

private:
    GameConfig cfg;
    Sim sim, demo;
    FightFx fx, demoFx;
    CpuBrain cpu{ 1234 }, demoA{ 11 }, demoB{ 22 }, smokeCpu{ 99 };
    View view;
    TitleAnnouncer titleVoice;
    Mode mode = Mode::Start, controlsReturn = Mode::Title;
    bool vsCpu = true, training = false;
    Dummy dummy = Dummy::Stand;
    int dummyTimer = 0, menuIndex = 0, pauseIndex = 0, controlsIndex = 0, matchIndex = 0;
    bool matchMenuShown = false;
    double acc = 0, demoAcc = 0;
    float promptTimer = 0, bellTimer = 20, startClock = 0;
    std::mt19937 rng{ std::random_device{}() };
    int smokeFrames = -1, frameNo = 0, smokeMode = 0, smokeTick = 0, decapTick = -1, pendingShot = -1;
    float tiltBefore = 0, tiltAfter = 0, walkMin = 1e9f, walkMax = -1e9f, bodyAt = 0;   // dismemberment walk test
    float tiltBy[2][3] = {}; bool walkShots = true;
    double msUpdate = 0, msDraw = 0; int msFrames = 0;   // where a frame's time goes (smoke report)
    double preTime = 0, postTime = 0, lastFrameAt = 0; int preFrames = 0, postFrames = 0;   // frame rate before and after a decapitation (wall clock)   // smoke test: 0 versus CPU, 1 dismemberment test, 2 motion browser
    std::string pendingSpeech; float pendingTimer = 0;
    AttackId lastHit = AttackId::None;
    int effectsPercent = 180, backgroundIndex = 0;
    StageSound* playing = nullptr;
    std::vector<int> bgVoices;
    float thunderPending = -1; BufPtr pendingThunder;
    std::optional<Surface> trainingFloor;
    bool padWas[4] = {}, padsChecked = false;
    struct Later { float at; std::function<void()> fn; };
    std::vector<Later> scheduled; float clock = 0;
    struct TestItem { std::string cat, name; std::function<void()> play; };
    std::vector<TestItem> tests; int testIndex = 0;
    std::vector<std::string> controlLines;

    float R01() { return std::uniform_real_distribution<float>(0, 1)(rng); }
    void Say(const std::string& t, bool interrupt = true) { Speech::Say(t, interrupt); }
    void SayLater(const std::string& t, float s) { pendingSpeech = t; pendingTimer = s; }
    void After(float s, std::function<void()> f) { scheduled.push_back({ clock + s, std::move(f) }); }
    // the AI announcer when its lines exist, otherwise the screen reader / Windows voice
    void Call(const char* key, const std::string& fallback) { if (Announcer::Has(key)) Announcer::Say(key); else Say(fallback); }
    void MenuSound(bool select) { AudioEngine::Play(select ? Sfx::menuSelect : Sfx::menuMove, 0.8f, 1, false, 0, 0, 0.05f); }
    std::string Name() const { return cfg.name; }

    std::vector<std::string> MenuItems() {
        const char* sm = Speech::mode == SpeechMode::ScreenReader ? "Screen reader" : Speech::mode == SpeechMode::BuiltInVoice ? "Windows voice" : "Off";
        return { "Versus CPU", "Two Players", "Training", std::string("Stage: ") + Stage::StageName(stageChoice), "Background sound: " + Sfx::backgrounds[backgroundIndex].name,
                 std::string("CPU difficulty: ") + kDifficulty[cpu.level], std::string("Speech: ") + sm,
                 "Effects volume: " + std::to_string(effectsPercent) + "%", std::string("Bone crunch on hits: ") + (Sfx::boneCrunch ? "On" : "Off"), std::string("Blood amount: ") + kBloodNames[bloodChoice],
                 std::string("Ray tracing: ") + (view.rayTracing ? "On" : "Off"), "Lighting: " + LightingText(), "Weather: " + WeatherText(),
                 std::string("Kaito's footwear: ") + Sfx::FootwearName(footwear[0]), std::string("Vex's footwear: ") + Sfx::FootwearName(footwear[1]),
                 "Dismemberment test", "Motion library: " + std::to_string(motion.Count()) + " motion capture clips", "Sound test", "Controls", "Credits", "Quit" };
    }
    enum { ItemVsCpu, ItemTwo, ItemTraining, ItemStage, ItemBackground, ItemDifficulty, ItemSpeech, ItemVolume, ItemCrunch, ItemBlood, ItemRayTracing, ItemLighting, ItemWeather, ItemWearKaito, ItemWearVex, ItemDismember, ItemMotion, ItemSoundTest, ItemControls, ItemCredits, ItemQuit };
    static bool IsSetting(int i) { return i == ItemStage || i == ItemBackground || i == ItemDifficulty || i == ItemSpeech || i == ItemVolume || i == ItemCrunch || i == ItemBlood || i == ItemRayTracing || i == ItemLighting || i == ItemWeather || i == ItemWearKaito || i == ItemWearVex; }
    int bloodChoice = 2;   // blood amount: 0 realistic, 1 heavy, 2 extreme
    static constexpr const char* kBloodNames[3] = { "Realistic", "Heavy", "Extreme" };
    static constexpr float kBloodScale[3] = { 1, 3, 7 };
    int footwear[2] = { Sfx::Barefoot, Sfx::Barefoot };   // what each fighter wears on their feet
    // each fighter has one voice: a new cry cuts the last one off (nobody makes two sounds at once)
    int voiceId[2] = {}; float voiceUntil[2] = {};
    void Voice(int p, int kind, float chance, float x, bool urgent = false);
    bool guardWas[2] = {}, guardLowWas[2] = {};
    void GuardSounds(const MatchState& s);
    void BloodSounds(FightFx& f);
    float dropBudget = 3;   // blood drop sounds left this second
    // gore built fresh each time from random layers (pitch, level and timing varied), sized to what happened
    void Gore(int kind, float x, float y, float z, float strength);
    // a scene change (reset, new match, training, back to the title): everything still sounding from the last scene
    // fades out quickly and nothing scheduled from it plays later (a splat landing after a reset, say)
    void QuietScene() {
        sim.ghost[0] = sim.ghost[1] = false;   // both fighters are fighters again
        decapTick = -1;
        AudioEngine::FadeEffects(0.12f);
        scheduled.clear();
        for (int p = 0; p < 2; p++) { voiceId[p] = 0; voiceUntil[p] = 0; exertion[p] = 0; }
        dropBudget = 3;
    }
    // breathing: each fighter breathes faster and harder as they exert themselves and get hurt
    float exertion[2] = {}, breathTimer[2] = { 1.0f, 1.7f };
    bool inRangeSaid = false;
    void Breathing(float dt);
    // lighting: 0 follows the background sound's time of day, otherwise a fixed View preset (index + 1)
    int lightingChoice = 0;
    static int LightingFor(const std::string& key) {
        enum { Night, Sunset, Day, Overcast, Storm };
        if (key == "beach_sunrise") return 5;   // sunrise
        if (key == "courtyard" || key == "beach" || key == "church") return Sunset;
        if (key == "arena" || key == "cave" || key == "swamp") return Night;
        if (key == "storm") return Storm;
        if (key == "snow" || key == "factory") return Overcast;
        return Day;
    }
    // stages: Stage::Id for the floor layout and scenery; each comes with its own ambience and acoustics
    int stageChoice = Stage::Beach;
    static const char* StageKey(int id) { return id == Stage::Beach ? "beach_sunrise" : id == Stage::Temple ? "temple" : id == Stage::Cliff ? "clifftop" : "courtyard"; }
    void ApplyStage() {
        Stage::current = stageChoice;
        // how cold it is decides whether rain or snow falls: the cliff top is high and freezing
        float cold = stageChoice == Stage::Cliff ? 0.75f : stageChoice == Stage::Temple ? 0.35f : stageChoice == Stage::Courtyard ? 0.3f : 0.0f;
        fx.weather.cold = demoFx.weather.cold = cold;
        ApplyWeather();
        view.SetStage(stageChoice);
        for (size_t b = 0; b < Sfx::backgrounds.size(); b++) if (Sfx::backgrounds[b].key == StageKey(stageChoice)) backgroundIndex = (int)b;
        PlayBackground(backgroundIndex);
    }
    std::map<int, BufSet> sceneSounds;   // View::StageSoundKind -> recordings from the library
    void PlaySceneSounds();
    int libVoice = 0;
    void ApplyLighting() { view.lighting = lightingChoice ? lightingChoice - 1 : LightingFor(Sfx::backgrounds[backgroundIndex].key); }
    std::string LightingText() {
        std::string n = View::LightingName(lightingChoice ? lightingChoice - 1 : LightingFor(Sfx::backgrounds[backgroundIndex].key));
        return lightingChoice ? Cap(n) : "Match background, " + n;
    }
    // weather: 0 changes by itself (clear spells, cumulus, overcast, rain or snow, thunderstorms, fog), otherwise held
    int weatherChoice = 0;
    void ApplyWeather() { fx.weather.mode = demoFx.weather.mode = weatherChoice - 1; }
    std::string WeatherText() {
        bool inMatch = mode == Mode::Fight || mode == Mode::Paused;
        if (weatherChoice == 0) return std::string("Changing, now ") + WeatherSim::SkyName((inMatch ? fx : demoFx).weather.state);
        return Cap(WeatherSim::SkyName(weatherChoice - 1));
    }
    // weather sound: rain swelling and easing with the shower, wind with the weather, thunder after each flash
    // arriving at the speed of sound
    int lastStrikes[2] = {}, rainVoice = 0, windVoice = 0; float rainGain = 0, windGain = 0;
    BufPtr rainL, rainR, gustL, gustR; BufSet thunder; bool weatherLoaded = false;
    void WeatherSounds(const FightFx& f, float dt);
    std::string FloorName() { return trainingFloor ? Cap(Stage::Name(*trainingFloor)) : "Courtyard, all surfaces"; }
    std::vector<std::string> PauseItems() {
        if (!training) return { "Resume", "Restart match", "Controls", "Quit to main menu" };
        return { "Resume", std::string("Dummy: ") + kDummyNames[(int)dummy], std::string("Health refill: ") + (sim.trainingRefill ? "On" : "Off"),
                 "Floor: " + FloorName(), "Reset positions and clear blood", "Controls", "Quit to main menu" };
    }
    static bool IsTrainingSetting(int i) { return i >= 1 && i <= 3; }

    bool Navigate(int& index, int count) {
        int old = index;
        if (MenuUp()) index = (index + count - 1) % count;
        if (MenuDown()) index = (index + 1) % count;
        if (Pressed({ KEY_HOME, KEY_PAGE_UP })) index = 0;
        if (Pressed({ KEY_END, KEY_PAGE_DOWN })) index = count - 1;
        if (index == old) return false;
        MenuSound(false);
        return true;
    }

    std::string AllControls() { std::string s; for (size_t i = 0; i + 1 < controlLines.size(); i++) s += controlLines[i] + " "; return s; }
    void BuildControls();
    void PlayBackground(int index);
    void AmbientExtras(float dt);
    void CrowdReact();
    void HandleEvents(Sim& s, FightFx& f, bool audible);
    void CheckControllers();
    void StartMatch(bool cpuP2);
    void StartTraining();
    void StartDismemberTest();
    // motion capture: the CMU library (2,546 clips); fighting-stance idles for each fighter; a browser that plays any clip on Kaito
    MotionLibrary motion;
    bool browsing = false; int browseClip = 0; int motionIdles[2] = {}; std::string motionSetInfo;
    void SetupMotion();
    void StartMotionBrowser();
    void SayClip(bool interrupt = true);
    Buttons DummyInput();
    void OpenPause();
    void UpdateStart(float dt);
    bool UpdateTitle(float dt);
    void ChangeSetting(int item, int dir);
    void RunDemo(float dt);
    void OpenControls(Mode returnTo);
    void UpdateControls(float dt);
    void UpdateFight(float dt);
    void ResetTraining();
    void UpdateMatchOver(float dt);
    void SpeakStatus();
    void UpdatePause();
    void ChangeTrainingSetting(int item, int dir);
    void Resume() { mode = Mode::Fight; acc = 0; MenuSound(true); Say("Resumed"); }
    void ToTitle();
    void BuildSoundTest();
    void OpenSoundTest();
    std::string TestText(int i);
    void UpdateSoundTest(float dt);
    void StepFight(Buttons p0, Buttons p1);
    void ReportInjuries(FightFx& f, bool audible);
    // drawing
    void DrawStartScreen();
    void DrawTitleOverlay();
    void DrawControls(bool overlay);
    void DrawSoundTest();
    void DrawPause();
    void DrawMatchMenu();
    std::string Credits();
};

void Game::BuildControls() {
    controlLines = {
        "Player 1 movement: A and D to walk, W to jump, S to crouch.",
        "Player 1 attacks, laid out like controller buttons: J front punch, I back punch, K front kick, L back kick. Hold Space or O to block.",
        "Player 2 movement: arrow keys. Up to jump, down to crouch.",
        "Player 2 attacks: number pad 4 front punch, 8 back punch, 2 front kick, 6 back kick, hold 0 to block. Without a number pad: Delete, Home, End and Page Down, with right Shift or right Control to block.",
        "Versus CPU and training: you can use either set of keys, or any controller.",
        "Controller, Mortal Kombat layout: left stick or d-pad to move, up to jump, down to crouch. Square or X front punch, Triangle or Y back punch, Cross or A front kick, Circle or B back kick. Hold the right trigger to block.",
        "Attack heights: every attack is high, mid, low or overhead, and each sounds different as it swings. High is a crisp whoosh, mid a middle whoosh, low a low whoosh with a foot scraping the floor, overhead a deep whoosh after a push off the floor.",
        "Blocking: hold block to block standing. Hold block and down to block crouching. Walking backward does not block, and you cannot block in the air.",
        "Block rules: standing block stops high, mid and overhead attacks, but not lows. Crouching block stops high, mid and low attacks, but not overheads. High attacks also miss you completely while you crouch.",
        "Standing moves: front punch, a fast high jab. Back punch, a heavy high straight. Front kick, mid. Back kick, a high roundhouse. Hold toward your opponent and press back punch for an overhead hammer fist.",
        "Crouching moves, hold down: front punch is a crouching jab, mid. Back punch is an uppercut that launches. Front kick is a low kick. Back kick is a sweep that knocks down.",
        "Jump attack: press any attack in the air. Jump attacks are overheads, so they must be blocked standing.",
        "Frame data is realistic: the jab is the fastest move and safe when blocked; heavy moves are slower and you can be punished after they're blocked.",
        "Combos: light attacks chain into heavier ones. Front kick into the heavy attacks. Back punch into back kick, uppercut or sweep.",
        "Injuries are real: bones and organs inside each fighter can break or bruise. A broken nose or jaw bleeds from the mouth. Blood stays on the floor for the whole match, or until you reset training.",
        "Floors, left to right: grass, a dirt path, gravel, a shallow stream, the stone court in the middle where both fighters start, an iron grate, a wooden deck, and sand. Footsteps, jumps, landings and falls all sound like the surface under each fighter. "
        "The stream is ankle deep and really moves: steps and falls make waves and spray, and it carries blood away downstream. Blood behaves differently on every floor: it soaks into sand, dirt and snow, beads on the iron grate and drains through it, spreads wide on stone, and the rain washes it. Bodies slide further on snow than on sand.",
        "Listening: sound is in stereo, for speakers or headphones. Footsteps, swings and hits pan left or right to where each fighter stands, with real echoes off the walls. Kaito's footsteps are slightly lower pitched than Vex's. Torches crackle on the left and right.",
        "Controller menus: d-pad or stick to move, Cross or A to select, Circle or B to go back, Options or Start to pause. The Create or View button reads the fight status in a match, and the controls elsewhere.",
        "Two players: controller 1 is Kaito, controller 2 is Vex. With one controller, the second player uses the keyboard.",
        "Training: Escape or Start opens the training menu. The dummy can stand, crouch, block, block correctly, jump, attack at one height, attack with mixed heights, or fight back. R or the left bumper resets positions and clears the blood. After every hit or combo you hear the damage.",
        "During a fight, F2, Tab or the Create button reads health, time, distance, side, and the floor under each fighter.",
        "Anywhere: F1 reads all controls, Escape pauses or goes back, F11 switches full screen.",
        "Back",
    };
}

std::string Game::Credits() {
    return std::string(Sfx::Credits()) +
        " Fighters: MakeHuman base mesh, skeleton, skins, hair, eyes and eyebrows, by the MakeHuman team, CC0; the faces and bodies are synthetic, not scans of real people. "
        "Stage models and surface textures: Poly Haven, CC0. Sound library: about 3,600 recordings from BigSoundBank.com, Joseph Sardin and contributors, CC0. "
        "Hawk call: Roadside Hawk Belize by Nosferattus, Wikimedia Commons, CC0. Human anatomy: BodyParts3D, copyright The Database Center for Life Science, licensed under Creative Commons Attribution 4.0. "
        "Motion capture: the CMU Graphics Lab Motion Capture Database, mocap.cs.cmu.edu, created with funding from NSF EIA-0196217. Physics: Jolt Physics by Jorrit Rouwe, MIT. "
        "Graphics: raylib by Ramon Santamaria, zlib licence. Announcer voice: Chatterbox by Resemble AI, MIT. Screen reader speech: NVDA controller client by NV Access.";
}

// ---------------------------------------------------------------------------------------- background sound
void Game::PlayBackground(int index) {
    StageSound& bg = Sfx::backgrounds[index];
    if (playing == &bg) return;
    for (int id : bgVoices) AudioEngine::FadeVoice(id, 0, 1.5f);
    bgVoices.clear();
    if (playing && playing->key != "courtyard") { StageSound* old = playing; After(2.0f, [this, old] { if (playing != old) Sfx::UnloadBackground(*old); }); }
    playing = &bg;
    Sfx::LoadBackground(bg);
    AudioEngine::SetSpace(bg.key);   // the acoustics (reverb, air, echoes) of this kind of place
    view.weather = bg.weather;
    fx.SetWeather(bg.weather); demoFx.SetWeather(bg.weather);   // rain and snow fall physically, wet the ground, soak the fighters
    ApplyLighting();
    bellTimer = 4 + R01() * 6;
    if (bg.key == "courtyard") {
        if (Sfx::nightBed) {
            bgVoices.push_back(AudioEngine::Play(Sfx::nightBed, 0.32f, 1, false, 0, 0, 0, true, -0.55f, 3, true));
            auto other = std::make_shared<Buf>(Sfx::nightBed->size());
            size_t half = other->size() / 2;
            for (size_t i = 0; i < other->size(); i++) (*other)[i] = (*Sfx::nightBed)[(i + half) % other->size()];
            bgVoices.push_back(AudioEngine::Play(other, 0.32f, 1, false, 0, 0, 0, true, 0.55f, 3, true));
        }
        bgVoices.push_back(AudioEngine::Play(Sfx::wind, 0.22f, 1, false, 0, 0, 0, true, -0.75f, 3, true));
        bgVoices.push_back(AudioEngine::Play(Sfx::windB, 0.22f, 1, false, 0, 0, 0, true, 0.75f, 3, true));
        bgVoices.push_back(AudioEngine::Play(Sfx::crickets, 0.16f, 1, true, -12, 9, 0.1f, true, 0, 3, true, 0.2f));
        bgVoices.push_back(AudioEngine::Play(Sfx::cricketsB, 0.14f, 1, true, 13, 10, 0.1f, true, 0, 3, true, 0.2f));
    } else if (bg.l) {
        bgVoices.push_back(AudioEngine::PlayStereo(bg.l, bg.r, bg.bedGain, true, 2.5f));
        if (bg.layerL) bgVoices.push_back(AudioEngine::PlayStereo(bg.layerL, bg.layerR, bg.bedGain * bg.layerGain, true, 3.5f));
    }
    // the courtyard's two braziers burn on every background
    bgVoices.push_back(AudioEngine::Play(Sfx::fireA, 0.75f, 1, true, -View::TorchX, View::TorchZ, 0.1f, true, 0, 2, true, 1.1f));
    bgVoices.push_back(AudioEngine::Play(Sfx::fireB, 0.75f, 1, true, View::TorchX, View::TorchZ, 0.1f, true, 0, 2, true, 1.1f));
}

void Game::AmbientExtras(float dt) {
    if (!playing) return;
    StageSound& bg = *playing;
    if (thunderPending >= 0 && (thunderPending -= dt) < 0) {
        float x = (R01() < 0.5f ? -1 : 1) * (20 + R01() * 40);
        AudioEngine::Play(pendingThunder, bg.shotGain, Sfx::Vary(0.05f), true, x, 50, 0.5f, false, 0, 0, true, 30);
    }
    bellTimer -= dt;
    if (bellTimer > 0) return;
    bellTimer = bg.shotMin + R01() * (bg.shotMax - bg.shotMin);
    float side = R01() < 0.5f ? -1.0f : 1.0f;
    if (bg.key == "courtyard") {
        float x = side * (10 + R01() * 20);
        if (R01() < 0.35f || Sfx::owls.empty()) AudioEngine::Play(Sfx::bellDistant, 1.6f, 0.9f, true, x, 40, 0.6f, false, 0, 0, true, 8);
        else AudioEngine::Play(Sfx::Pick(Sfx::owls), 0.9f, 1, true, x * 0.6f, 18, 0.3f, false, 0, 0, true, 7);
        return;
    }
    if (bg.shots.empty()) return;
    BufPtr shot = Sfx::Pick(bg.shots);
    if (bg.key == "storm") { view.Lightning(); pendingThunder = shot; thunderPending = 0.25f + R01() * 1.2f; return; }
    if (bg.key == "arena") return;
    float dist = bg.shotNear + R01() * (bg.shotFar - bg.shotNear);
    AudioEngine::Play(shot, bg.shotGain, Sfx::Vary(0.04f), true, side * dist * (0.4f + 0.6f * R01()), dist * 0.8f, 0.4f, false, 0, 0, true, 1.5f);
}

void Game::WeatherSounds(const FightFx& f, float dt) {
    if (!playing) return;
    const WeatherSim& w = f.weather;
    if (!weatherLoaded) {   // first frame on the title screen: decode the weather recordings once
        weatherLoaded = true;
        if (!SoundLibrary::Stereo("1019", rainL, rainR)) rainL = rainR = SoundLibrary::Mono("1289");       // summer rain on a terrace
        if (!SoundLibrary::Stereo("0146", gustL, gustR)) gustL = gustR = SoundLibrary::Mono("0595");       // strong wind
        for (const char* id : { "2718", "3113", "3114", "3115", "3116", "3179", "3180", "3181", "3182", "3183", "3184" })
            if (BufPtr b = SoundLibrary::Mono(id)) thunder.push_back(b);
    }
    bool bgRain = playing->weather != 0;   // the storm and snow backgrounds already carry their own weather sound
    // rain: the bed swells and eases with the shower (snow falls silently)
    float rainTarget = (!bgRain && w.kind == 1) ? 0.15f + 0.55f * w.precip : 0.0f;
    if (rainL && std::fabs(rainTarget - rainGain) > 0.02f) {
        if (!rainVoice && rainTarget > 0) rainVoice = AudioEngine::PlayStereo(rainL, rainR, 0.0f, true, 0.0f);
        if (rainVoice) AudioEngine::FadeVoice(rainVoice, rainTarget, 3.0f);
        rainGain = rainTarget;
    }
    // wind rising with fronts and storms
    float windTarget = bgRain ? 0.0f : std::clamp((w.wind - 1.2f) / 4.0f, 0.0f, 1.0f) * 0.35f;
    if (gustL && std::fabs(windTarget - windGain) > 0.02f) {
        if (!windVoice && windTarget > 0) windVoice = AudioEngine::PlayStereo(gustL, gustR, 0.0f, true, 0.0f);
        if (windVoice) AudioEngine::FadeVoice(windVoice, windTarget, 4.0f);
        windGain = windTarget;
    }
    // lightning: the flash now, the thunder when the sound has covered the distance (343 m/s); far strikes rumble low
    int idx = &f == &fx ? 0 : 1;
    if (w.strikes != lastStrikes[idx]) {
        lastStrikes[idx] = w.strikes;
        if (playing->key == "storm" || thunder.empty()) return;   // the storm background runs its own lightning
        float dist = w.strikeDistance;
        view.Lightning(std::clamp(2500.0f / dist, 0.25f, 1.0f));
        BufPtr clap = Sfx::Pick(thunder);
        float x = (R01() < 0.5f ? -1 : 1) * (30 + R01() * 60), gain = std::clamp(1800.0f / dist, 0.25f, 1.1f), pitch = dist > 3000 ? 0.85f : 1.0f;
        After(dist / 343.0f, [clap, x, gain, pitch] { AudioEngine::Play(clap, gain, pitch * Sfx::Vary(0.05f), true, x, 60, 0.5f, false, 0, 0, true, 30); });
    }
    (void)dt;
}

void Game::CrowdReact() {
    if (!playing || playing->key != "arena") return;
    for (size_t i = 0; i < playing->shots.size(); i++) {
        BufPtr shot = playing->shots[i]; float gain = playing->shotGain;
        float x = (R01() < 0.5f ? -1 : 1) * (6 + R01() * 8);
        After(i * 0.35f, [shot, gain, x] { AudioEngine::Play(shot, gain, 1, true, x, 8, 0.4f, false, 0, 0, true, 3); });
    }
}

// ---------------------------------------------------------------------------------------- events
void Game::HandleEvents(Sim& s, FightFx& f, bool audible) {
    for (const SimEvent& e : s.events) {
        bool goneBefore[2] = { f.Decapitated(0), f.Decapitated(1) };
        f.OnEvent(e, s.s);
        int who = e.player;
        // a decapitated body lies still: the Sim's dummy carrying on makes no sound, and nothing more lands on it
        if (who >= 0 && who < 2 && goneBefore[who] && e.type != EvType::Hit && e.type != EvType::Block && e.type != EvType::KO && e.type != EvType::ComboEnd) continue;
        if ((e.type == EvType::Hit || e.type == EvType::Block) && who >= 0 && who < 2 && goneBefore[1 - who]) continue;
        auto play = [&](const BufPtr& b, float gain, float pitch, float y = 1.0f) { if (audible) AudioEngine::Play(b, gain, pitch, true, M(e.x), 0, 0.2f, false, 0, 0, false, y); };
        switch (e.type) {
        case EvType::RoundIntro: {
            f.NewRound();
            bool final = s.s.p[0].wins == Sim::WinsNeeded - 1 && s.s.p[1].wins == Sim::WinsNeeded - 1;
            if (!audible) break;
            view.ResetHud();
            view.Announce(final ? "FINAL ROUND" : "ROUND " + std::to_string(e.value), 1.2f, { 255, 235, 200, 255 });
            AudioEngine::Play(final ? Sfx::bellFinal : Sfx::bellRound, 0.75f, 1, false, 0, 0, 0.35f);
            std::string key = final ? "final_round" : "round_" + std::to_string(std::min(e.value, 3));
            After(0.6f, [this, key, final, e] { Call(key.c_str(), final ? "Final round" : "Round " + std::to_string(e.value)); });
            break;
        }
        case EvType::FightStart:
            if (audible) { view.Announce("FIGHT!", 0.8f, { 255, 120, 70, 255 }); Call("fight", "Fight!"); }
            break;
        case EvType::Footstep:
            {   // in a pool the wet sound takes over from the dry step (its splash comes from the liquid film); bloody soles peel off the floor
                bool wet = f.film.LiquidAt(M(e.x), 0, f.ground) > 3e-4f;
                play(Sfx::Pick(Sfx::Steps(footwear[who], e.value)), kStepGain[e.value] * StepLevel() * (wet ? 0.4f : 1.0f), StepPitch(who), 0.02f);
                if (!wet && f.BloodyFeet(who) > 0 && !Sfx::stickyStep.empty()) play(Sfx::Pick(Sfx::stickyStep), 0.12f + 0.05f * f.BloodyFeet(who), Sfx::Vary(0.05f), 0.02f);
            }
            if (!Sfx::clothMove.empty() && R01() < 0.35f) play(Sfx::Pick(Sfx::clothMove), 0.5f, Sfx::Vary(0.03f), 0.95f);   // shorts and top moving with the stride
            view.OnFootfall(M(e.x), 0.3f, (Surface)e.value);
            break;
        case EvType::Crouch:
            play(Sfx::Pick(Sfx::crouchRustle), 0.5f, Pitch(who), 0.8f);
            break;
        case EvType::Jump:
            play(Sfx::Pick(Sfx::Steps(footwear[who], e.value)), kStepGain[e.value] * 1.1f, StepPitch(who), 0.02f);
            if (audible) Voice(who, Sfx::VoJump, 0.35f, M(e.x));
            exertion[who] = std::min(1.0f, exertion[who] + 0.1f);
            play(Sfx::Pick(Sfx::swingBy[(int)AttackId::FrontPunch]), 0.2f, 0.7f, 1.0f);
            view.OnFootfall(M(e.x), 0.6f, (Surface)e.value);
            break;
        case EvType::Land:
            play(Sfx::Pick(Sfx::Lands(footwear[who], e.value)), 0.8f * StepLevel(), StepPitch(who), 0.02f);
            view.OnFootfall(M(e.x), 1.0f, (Surface)e.value);
            break;
        case EvType::Startup: {
            const AttackData& d = Sim::Attack((AttackId)e.value);
            if (audible) Voice(who, d.heavy ? Sfx::VoHeavy : Sfx::VoEffort, d.heavy ? 0.7f : 0.3f, M(e.x));
            exertion[who] = std::min(1.0f, exertion[who] + (d.heavy ? 0.16f : 0.09f));
            if (d.height == Height::Low) play(Sfx::Pick(Sfx::Steps(footwear[who], e.value2)), kStepGain[e.value2] * 0.8f * StepLevel(), StepPitch(who), 0.02f);
            if ((AttackId)e.value == AttackId::Overhead) play(Sfx::Pick(Sfx::Steps(footwear[who], e.value2)), kStepGain[e.value2] * StepLevel(), StepPitch(who), 0.02f);
            break;
        }
        case EvType::Swing:
            play(Sfx::Pick(Sfx::swingBy[e.value]), 0.55f, Sfx::Vary(0.05f), M(e.y) > 0 ? M(e.y) : 1.2f);
            if ((AttackId)e.value == AttackId::Sweep) play(Sfx::Pick(Sfx::Steps(footwear[who], e.value2)), kStepGain[e.value2] * 0.9f, StepPitch(who), 0.02f);
            break;
        case EvType::WrongGuard:
            if (audible && training && who == 0) {
                Height h = Sim::Attack((AttackId)e.value).height;
                Say(h == Height::Low ? "Low! Block crouching." : h == Height::Overhead ? "Overhead! Block standing." : "Hit through block.");
            }
            break;
        case EvType::GetUp:
            play(Sfx::Pick(Sfx::crouchRustle), 0.6f, Pitch(who), 0.5f);
            if (audible) Voice(who, Sfx::VoEffort, 0.45f, M(e.x));
            play(Sfx::Pick(Sfx::Steps(footwear[who], e.value)), kStepGain[e.value] * StepLevel(), StepPitch(who), 0.02f);
            break;
        case EvType::Hit: {
            bool heavy = Sim::Attack((AttackId)e.value).heavy;
            lastHit = (AttackId)e.value;
            play(Sfx::Pick(Sfx::hit[e.value]), heavy ? 1.0f : 0.85f, Sfx::Vary(0.04f), M(e.y));
            if (audible && heavy && !Sfx::mkSplat.empty() && (f.damage[1 - who].bleeding[0] > 0.05f || f.damage[1 - who].mouthBlood > 0.1f))
                play(Sfx::Pick(Sfx::mkSplat), 0.45f, Sfx::Vary(0.05f), M(e.y));   // the blow lands wet
            if (audible && s.s.p[1 - who].health > 0 && !f.Decapitated(1 - who)) Voice(1 - who, heavy ? Sfx::VoBigPain : Sfx::VoPain, heavy ? 0.9f : 0.5f, M(e.x), true);
            view.OnHit(M(e.x), M(e.y), heavy, false, s.s.p[who].facing);
            view.ShowCombo(who, s.s.p[who].combo);
            break;
        }
        case EvType::Block: {
            bool heavy = Sim::Attack((AttackId)e.value).heavy, low = e.value2 == 1;
            play(Sfx::Pick(low ? Sfx::crouchBlockBy[e.value] : Sfx::blockBy[e.value]), heavy ? 0.9f : 0.75f, Sfx::Vary(0.05f), M(e.y));
            if (audible && heavy) Voice(1 - who, Sfx::VoEffort, 0.3f, M(e.x));
            view.OnHit(M(e.x), M(e.y), heavy, true, s.s.p[who].facing);
            if (audible && training)
                Say(who == 0 ? Cap(Sim::Attack((AttackId)e.value).name) + " blocked"
                             : std::string("You blocked ") + Sim::HeightName(Sim::Attack((AttackId)e.value).height) + (low ? ", crouching" : ", standing"));
            break;
        }
        case EvType::ComboEnd:
            if (audible && training && who == 0)
                Say(e.value2 > 1 ? std::to_string(e.value2) + " hit combo, " + std::to_string(e.value) + " damage"
                                 : Cap(lastHit != AttackId::None ? Sim::Attack(lastHit).name : "hit") + ", " + std::to_string(e.value) + " damage");
            break;
        case EvType::Refill:
            if (audible) AudioEngine::Play(Sfx::refill, 0.6f, who == 0 ? 1.0f : 1.12f, false, 0, 0, 0.15f);
            break;
        case EvType::KO:
            view.OnKO();
            if (audible) Voice(1 - who, Sfx::VoKO, 1.0f, M(e.x), true);
            if (audible) {
                AudioEngine::Play(Sfx::ko, 1.0f, 1, true, M(e.x), 0, 0.35f, false, 0, 0, false, 1.0f);
                CrowdReact();
                view.Announce("K.O.", 2.2f, { 255, 70, 60, 255 });
                After(0.4f, [this] { Call("ko", "K.O.!"); });
            }
            break;
        case EvType::BodyFall:
            play(Sfx::Pick(Sfx::fallOn[e.value]), 1.0f, 1, 0.1f);
            if (audible && s.s.p[who].health > 0) Voice(who, Sfx::VoPain, 0.45f, M(e.x));
            view.OnFootfall(M(e.x), 2.2f, (Surface)e.value);
            break;
        case EvType::TimeUp:
            if (audible) { view.Announce("TIME", 2, { 255, 220, 120, 255 }); Call("time", "Time!"); }
            break;
        case EvType::RoundWin:
            if (audible && s.s.p[who].wins < Sim::WinsNeeded)
                SayLater(std::string(who == 0 ? "Kaito" : "Vex") + " wins the round. Rounds: Kaito " + std::to_string(s.s.p[0].wins) + ", Vex " + std::to_string(s.s.p[1].wins) + ".", 1.6f);
            break;
        case EvType::MatchWin:
            if (audible) {
                promptTimer = 0; matchMenuShown = false; matchIndex = 0;
                AudioEngine::Play(Sfx::matchGong, 0.7f, 1, false, 0, 0, 0.35f);
                view.Announce(std::string(kLooks[who].name) + " WINS", 99, { 255, 215, 90, 255 }, vsCpu ? (who == 0 ? "You win!" : "CPU wins") : "Player " + std::to_string(who + 1) + " wins");
                const char* key = vsCpu ? (who == 0 ? "you_win" : "you_lose") : (who == 0 ? "p1_wins" : "p2_wins");
                After(0.8f, [this, key, who] { Call(key, std::string(who == 0 ? "Kaito" : "Vex") + " wins the match!"); });
            }
            break;
        case EvType::LowHealth:
            if (audible) Say(std::string(who == 0 ? "Kaito" : "Vex") + ", low health.", false);
            break;
        default: break;
        }
    }
}

// a fighter's voice, from their head, as recorded (no pitch shifting): efforts and jumps only some of the time
void Game::Voice(int p, int kind, float chance, float x, bool urgent) {
    if (R01() > chance) return;
    if (!urgent && clock < voiceUntil[p]) return;   // still crying out: don't pile up
    const BufSet& set = Sfx::voice[p][kind];
    if (set.empty()) return;
    if (voiceId[p] && clock < voiceUntil[p]) AudioEngine::FadeVoice(voiceId[p], 0, 0.04f);
    BufPtr b = Sfx::Pick(set);
    voiceId[p] = AudioEngine::Play(b, 0.85f, 1, true, x, 0, 0.25f, false, 0, 0, false, 1.6f);
    voiceUntil[p] = clock + (float)b->size() / AudioEngine::Rate;
}

// breathing, one breath at a time from the fighter's chest: about every 3.5 s at rest, every 0.9 s when spent,
// louder as they tire; a fighter crying out doesn't breathe at the same moment; nobody breathes once knocked out or killed
void Game::Breathing(float dt) {
    for (int p = 0; p < 2; p++) {
        const Fighter& f = sim.s.p[p];
        exertion[p] = std::max(0.0f, exertion[p] - dt * 0.035f);
        if (f.state == FState::KO || fx.Decapitated(p) || Sfx::breath[p].empty()) continue;
        float hurt = 1.0f - (float)f.health / Sim::MaxHealth, effort = std::clamp(exertion[p] + hurt * 0.45f, 0.0f, 1.0f);
        breathTimer[p] -= dt;
        if (breathTimer[p] > 0) continue;
        breathTimer[p] = (3.5f - 2.6f * effort) * (0.85f + 0.3f * R01());
        if (clock < voiceUntil[p]) continue;
        AudioEngine::Play(Sfx::Pick(Sfx::breath[p]), 0.12f + 0.45f * effort, 1, true, f.x * 0.001f, 0, 0.1f, false, 0, 0, false, 1.5f);
    }
}

// raising the guard (holding block): sleeves and skin brushing as the forearms come up, or the body dropping
// behind them for a low guard; switching between high and low guard rustles again
void Game::GuardSounds(const MatchState& s) {
    for (int p = 0; p < 2; p++) {
        const Fighter& f = s.p[p];
        bool can = f.state == FState::Idle || f.state == FState::Walk || f.state == FState::Crouch || f.state == FState::Blockstun;
        bool guard = can && (f.prevInput & BtnBlock), low = guard && Sim::IsCrouched(f);
        if (guard && (!guardWas[p] || low != guardLowWas[p]) && f.state != FState::Blockstun)
            AudioEngine::Play(Sfx::Pick(low ? Sfx::guardLow : Sfx::guardHigh), low ? 0.55f : 0.5f, Sfx::Vary(0.02f), true, M(f.x), 0, 0.1f, false, 0, 0, false, low ? 0.8f : 1.3f);
        guardWas[p] = guard; guardLowWas[p] = low;
    }
}

// Gore, put together at the moment it happens so no two sound alike: each layer is picked at random from its set,
// pitched and levelled a little differently, and placed a few milliseconds apart. Sized to the event: a strong jet is
// louder, heavier and lower, a weak one thin; a big splat has a deep thump under it, a small one doesn't.
//   kind 0 the neck tearing through, 1 a heartbeat's gush (strength = pressure), 2 a splat (strength = how much)
void Game::Gore(int kind, float x, float y, float z, float strength) {
    auto layer = [&](const BufSet& set, float gain, float pitch, float delay) {
        if (set.empty() || gain <= 0.01f) return;
        BufPtr b = Sfx::Pick(set);
        float pv = pitch * (0.94f + 0.12f * R01()), gv = gain * (0.85f + 0.3f * R01());
        if (delay <= 0.001f) AudioEngine::Play(b, gv, pv, true, x, z, 0.25f, false, 0, 0, false, y);
        else After(delay, [b, gv, pv, x, y, z] { AudioEngine::Play(b, gv, pv, true, x, z, 0.25f, false, 0, 0, false, y); });
    };
    float s = std::clamp(strength, 0.0f, 1.0f);
    if (kind == 0) {
        // levels balanced so the stack peaks near full scale instead of slamming the limiter (crisp, not crushed)
        layer(Sfx::mkDecap, 0.8f, 1.0f, 0);
        layer(Sfx::boneBreak, 0.5f, 0.95f, 0.004f + 0.01f * R01());       // the spine
        layer(Sfx::fleshTear, 0.55f, 1.0f, 0.03f + 0.03f * R01());        // skin and muscle giving way
        layer(Sfx::goreSplat, 0.55f, 0.9f, 0.08f + 0.05f * R01());        // the burst
        layer(Sfx::arterial, 0.4f, 0.85f, 0.12f + 0.05f * R01());         // the first jet
        layer(Sfx::goreThump, 0.55f, 1.0f, 0);
    } else if (kind == 1) {
        float pitch = 1.1f - 0.25f * s;                                   // a strong jet is heavier and lower
        layer(Sfx::arterial, 0.25f + 0.45f * s, pitch, 0);
        layer(Sfx::goreSplat, 0.1f + 0.3f * s, pitch, 0.01f + 0.02f * R01());
        if (s > 0.4f) layer(Sfx::goreThump, 0.2f * s, 1.0f, 0);
        if (R01() < 0.3f) layer(Sfx::gurgle, 0.15f + 0.2f * s, 1.0f, 0.05f + 0.1f * R01());   // air through the cut windpipe
    } else {
        layer(Sfx::goreSplat, 0.2f + 0.45f * s, 1.15f - 0.3f * s, 0);
        if (s > 0.5f) layer(Sfx::goreThump, 0.3f * s, 1.0f, 0);
        if (s > 0.7f && R01() < 0.5f) layer(Sfx::mkSplat, 0.3f * s, 1.0f, 0.01f);
    }
}

// Blood sounds, Mortal Kombat style where it counts (the decapitation, each spurt, big splats are layered and heavy),
// natural for the small stuff (a drop's tick or pat). Drops share a budget of about six sounds a second, so a burst
// or a long ooze is heard as a few drops, never an endless patter, and slow drips from an ooze are quiet.
void Game::BloodSounds(FightFx& f) {
    float dt = 1.0f / Sim::FPS;
    dropBudget = std::min(3.0f, dropBudget + dt * 6.0f);
    for (const auto& g : f.TakeGoreEvents()) {
        if (g.kind == 0) {   // the head comes off: spine cracking, the neck tearing, a burst of blood, all at once
            Gore(0, g.x, g.y, g.z, 1);
            After(0.2f, [this, g] { Gore(2, g.x, 0.1f, g.z, 1); });   // the first of it hitting the floor
            if (training) SayLater("Decapitated. R or left bumper to reset and try again.", 4.0f);
            inRangeSaid = false;
        } else if (g.kind == 1) {   // a heartbeat's gush, weaker as the pressure falls; now and then air bubbling through the cut windpipe
            Gore(1, g.x, g.y, g.z, g.strength);
        } else if (g.kind == 3) {   // the body hitting the ground (in its own blood)
            AudioEngine::Play(Sfx::Pick(Sfx::fallOn[(int)Stage::SurfaceAt((int)(g.x * 1000))]), 1.0f, 1, true, g.x, g.z, 0.2f, false, 0, 0, false, 0.1f);
            Gore(2, g.x, 0.1f, g.z, 0.8f);
        } else {   // the head landing
            Gore(2, g.x, 0.1f, g.z, 0.7f);
            AudioEngine::Play(Sfx::Pick(Sfx::fallOn[(int)Stage::SurfaceAt((int)(g.x * 1000))]), 0.4f, 1.15f, true, g.x, g.z, 0.2f, false, 0, 0, false, 0.05f);
        }
    }
    // feet in liquid on the floor: a splash in a deep blood pool, a wet squelch in a shallower one, the sticky peel of a
    // thin or clotting film; plain water splashes
    for (const auto& s : f.TakeSplashEvents()) {
        bool blood = s.bloodShare > 0.4f;
        const BufSet* set = &Sfx::liquidStep;
        if (blood) set = (s.depth > 1.2e-3f || s.landing) ? &Sfx::bloodSplash : s.depth > 2.5e-4f ? &Sfx::bloodStep : &Sfx::stickyStep;
        if (set->empty()) set = &Sfx::liquidStep;
        if (set->empty()) continue;
        float g = std::clamp(0.35f + s.depth * 300.0f, 0.3f, 1.0f) * (s.landing ? 1.3f : 1.0f);
        float pitch = std::clamp(1.12f - s.depth * 80.0f, 0.82f, 1.12f) * Sfx::Vary(0.05f);   // a deeper pool sounds lower and fuller
        AudioEngine::Play(Sfx::Pick(*set), g, pitch, true, s.x, s.z, 0.15f, false, 0, 0, false, 0.02f);
        if (s.landing && blood) Gore(2, s.x, 0.02f, s.z, std::clamp(s.depth * 400.0f, 0.2f, 0.8f));
    }
    auto hits = f.TakeBloodHits();
    if (hits.empty()) return;
    std::sort(hits.begin(), hits.end(), [](const FightFx::BloodHit& a, const FightFx::BloodHit& b) { return a.volume * a.speed > b.volume * b.speed; });
    for (const auto& h : hits) {
        if (dropBudget < 1) break;
        float ml = h.volume * 1e6f;                       // millilitres
        if (ml < 0.01f || h.speed < 0.6f) continue;       // mist and slow ooze settle silently
        bool big = ml > 0.25f && h.speed > 2.0f;
        if (big && h.where == 0) { Gore(2, h.x, std::max(0.0f, h.y), h.z, std::clamp(std::sqrt(ml) * 0.6f * std::min(1.0f, h.speed / 4.0f), 0.2f, 1.0f)); dropBudget -= 1; continue; }
        const BufSet& set = h.where == 2 ? Sfx::bloodOnBody : big ? Sfx::bloodSplat[(int)h.surface] : Sfx::bloodDrop[(int)h.surface];
        if (set.empty()) continue;
        float g = std::clamp(0.15f + 0.4f * std::sqrt(ml) * std::min(1.0f, h.speed / 4.0f), 0.08f, big ? 0.6f : 0.4f);
        float pitch = std::clamp(1.35f - 0.6f * std::cbrt(ml), 0.75f, 1.4f) * Sfx::Vary(0.06f);   // small drops tick high, big ones land low
        AudioEngine::Play(Sfx::Pick(set), g, pitch, true, h.x, h.z, 0.15f, false, 0, 0, false, std::max(0.0f, h.y));
        dropBudget -= 1;
    }
}
void Game::ReportInjuries(FightFx& f, bool audible) {
    for (auto& [p, in] : f.TakeNewInjuries()) {
        std::string name = InjuryName(f.anatomy.parts[in.part].tissue, in.type);
        if (name.empty()) continue;
        if (audible) {
            view.ShowInjury(p, name);
            std::string lower = name; for (char& c : lower) c = (char)tolower((unsigned char)c);
            if (in.type == Injury::Fracture && !Sfx::boneBreak.empty()) AudioEngine::Play(Sfx::Pick(Sfx::boneBreak), 0.55f, 1, true, M(sim.s.p[p].x), 0, 0.1f, false, 0, 0, false, 1.4f);   // the bone giving way
            if (training || in.type == Injury::Fracture || in.type == Injury::Concussion)
                Say(std::string(p == 0 ? "Kaito" : "Vex") + ": " + lower, false);
        }
    }
}

void Game::StepFight(Buttons p0, Buttons p1) {
    sim.Step(p0, p1);
    for (int p = 0; p < 2; p++)   // the warm-up before a round, and the winner's after a knockout
        fx.warmup[p] = sim.s.phase == Phase::Intro || ((sim.s.phase == Phase::KO || sim.s.phase == Phase::MatchOver) && sim.s.roundWinner == p);
    HandleEvents(sim, fx, true);
    GuardSounds(sim.s);
    Breathing(1.0f / Sim::FPS);
    fx.Step(sim.s, 1.0f / Sim::FPS);
    BloodSounds(fx);
    ReportInjuries(fx, true);
}

void Game::CheckControllers() {
    for (int i = 0; i < 4; i++) {
        bool now = IsGamepadAvailable(i);
        if (now != padWas[i] && padsChecked) {
            const char* n = now ? GetGamepadName(i) : nullptr;
            Say(now ? "Controller " + std::to_string(i + 1) + " connected" + (n && *n ? std::string(", ") + n : "") + "." : "Controller " + std::to_string(i + 1) + " disconnected.", false);
            if (!now && mode == Mode::Fight && sim.s.phase == Phase::Fight) OpenPause();
        }
        padWas[i] = now;
    }
    padsChecked = true;
}

// ---------------------------------------------------------------------------------------- start screen + main menu
void Game::UpdateStart(float dt) {
    RunDemo(dt);
    titleVoice.Tick(dt);
    startClock += dt;
    if (StartKey() || MenuBack()) {
        titleVoice.Stop();
        MenuSound(true);
        mode = Mode::Title;
        auto items = MenuItems();
        Say("Main menu. " + ItemText(items, menuIndex) + ". Up and down to choose, Enter or Cross to select. F1 or the Create button for controls.");
    }
}

bool Game::UpdateTitle(float dt) {
    RunDemo(dt);
    auto items = MenuItems();
    if (Navigate(menuIndex, (int)items.size())) Say(ItemText(MenuItems(), menuIndex) + (IsSetting(menuIndex) ? ". Left and right to change." : ""));
    if (IsSetting(menuIndex)) { int dir = MenuRight() ? 1 : MenuLeft() ? -1 : 0; if (dir) ChangeSetting(menuIndex, dir); }
    if (MenuBack()) {
        if (menuIndex == ItemQuit) return true;
        menuIndex = ItemQuit; MenuSound(false);
        Say(ItemText(MenuItems(), menuIndex) + ". Press select, or back again, to quit.");
    }
    if (MenuOk()) {
        MenuSound(true);
        switch (menuIndex) {
        case ItemVsCpu: StartMatch(true); break;
        case ItemTwo: StartMatch(false); break;
        case ItemTraining: StartTraining(); break;
        case ItemDismember: StartDismemberTest(); break;
        case ItemMotion: StartMotionBrowser(); break;
        case ItemControls: OpenControls(Mode::Title); break;
        case ItemSoundTest: OpenSoundTest(); break;
        case ItemCredits: Say(Credits()); break;
        case ItemQuit: Say("Goodbye"); return true;
        default: ChangeSetting(menuIndex, 1); break;
        }
    }
    return false;
}

void Game::PlaySceneSounds() {
    // the scenery's sounds, from where they happen: gulls, waves breaking, the temple bell, eagles, stones...
    static const std::vector<std::vector<std::string>> specs = {
        { "2573:2.5:10", "0267:2.5:4" },          // SndGull
        { "0698:5:6", "0915:5:4", "1445:5:3" },    // SndWave
        { "1483", "1484", "1110" },                // SndBell
        { "raptor_2" },                            // SndEagle (CC0 hawk call, Wikimedia Commons)
        { "1022" },                                // SndRockfall
        { "2079", "2080", "2081", "2082", "2083", "2087", "2088", "2089" },   // SndChimes
        { "1632:3:5", "1633:3:5" },                // SndFlag
        { "0261", "0262", "1048" },                // SndShipBell
    };
    static const float gain[] = { 0.55f, 0.9f, 1.3f, 0.7f, 1.0f, 0.45f, 0.35f, 1.0f };
    for (const auto& e : view.TakeStageEvents()) {
        if (e.kind < 0 || e.kind >= (int)specs.size()) continue;
        BufSet& set = sceneSounds[e.kind];
        if (set.empty()) for (auto& sp : specs[e.kind]) for (auto& b : SoundLibrary::Shots(sp)) set.push_back(b);
        if (set.empty()) continue;
        AudioEngine::Play(Sfx::Pick(set), gain[e.kind], Sfx::Vary(0.04f), true, e.x, e.z, 0.4f, false, 0, 0, true, e.y);
    }
}

void Game::ChangeSetting(int item, int dir) {
    if (item == ItemStage) {
        stageChoice = (stageChoice + dir + Stage::Count) % Stage::Count;
        MenuSound(false);
        ApplyStage();
        static const char* desc[] = {
            "Stone courtyard inside a castle wall, with grass, a stream, an iron grate, a wooden deck and sand.",
            "Firm sand at dawn, the sun rising out of the sea behind the fighters, waves breaking, gulls, ships on the horizon, and the surf washing over the left end.",
            "A granite courtyard in front of a mountain temple, a gravel garden on the left and the wooden veranda on the right. Blossom falls, incense burns and a bronze bell rings now and then.",
            "Grass and rock at the edge of a sheer drop, mountains all around, cloud far below, eagles circling and a strong wind.",
        };
        Say(std::string("Stage: ") + Stage::StageName(stageChoice) + ". " + desc[stageChoice]);
        return;
    }
    if (item == ItemLighting) {
        int n = View::LightingCount() + 1;
        lightingChoice = (lightingChoice + dir + n) % n;
        ApplyLighting();
        MenuSound(false);
        Say("Lighting: " + LightingText());
        return;
    }
    if (item == ItemWeather) {
        weatherChoice = (weatherChoice + dir + 7) % 7;
        ApplyWeather();
        MenuSound(false);
        static const char* desc[] = {
            "The sky changes by itself over a match: clear spells, fair weather clouds, overcast, showers, thunderstorms and fog, each easing into the next over a minute or two.",
            "Clear sky. Sharp sun or moon shadows.",
            "Fair weather clouds. Cumulus drift over with the wind and their shadows sweep across the ground.",
            "Overcast. A grey cloud deck hides the sun; soft light, no hard shadows.",
            "Rain, or snow on the cold cliff top. The ground gets wet, prints fill with water, snow builds a layer.",
            "Thunderstorm. Heavy rain, strong wind, lightning, and thunder arriving a few seconds after each flash.",
            "Fog. The world closes in to a few hundred metres.",
        };
        Say("Weather: " + WeatherText() + ". " + desc[weatherChoice]);
        return;
    }
    if (item == ItemWearKaito || item == ItemWearVex) {
        int p = item == ItemWearKaito ? 0 : 1;
        footwear[p] = (footwear[p] + dir + Sfx::FootwearCount) % Sfx::FootwearCount;
        view.footwear[p] = footwear[p];
        fx.footwear[p] = demoFx.footwear[p] = footwear[p];
        int s = (int)Surface::Stone;   // a step on stone so you hear it
        AudioEngine::Play(Sfx::Pick(Sfx::Steps(footwear[p], s)), 0.9f, 1, false, 0, 0, 0.1f, false, p ? 0.4f : -0.4f);
        Say(std::string(p ? "Vex" : "Kaito") + "'s footwear: " + Sfx::FootwearName(footwear[p]) + ". On hard floors: " + Sfx::FootwearInfo(footwear[p]) + ".");
        return;
    }
    if (item == ItemRayTracing) {
        view.rayTracing = !view.rayTracing;
        MenuSound(false);
        Say(view.rayTracing ? "Ray tracing: On. Ray-traced shadows from the moon and both torches, reflections in water, puddles and blood, and contact shadows."
                            : "Ray tracing: Off. Simpler shadow map, no reflections, for slower graphics cards.");
        return;
    }
    if (item == ItemBlood) {
        bloodChoice = (bloodChoice + dir + 3) % 3;
        fx.goreScale = demoFx.goreScale = kBloodScale[bloodChoice];
        MenuSound(false);
        if (!Sfx::mkSplat.empty()) AudioEngine::Play(Sfx::Pick(Sfx::mkSplat), 0.4f + 0.2f * bloodChoice, 1, false, 0, 0, 0.2f);
        static const char* desc[] = { "Realistic: real human amounts. A decapitation loses about a litre.",
                                      "Heavy: three times as much blood from every wound.",
                                      "Extreme: about seven times as much, in the spirit of Mortal Kombat. A decapitation floods the floor." };
        Say(std::string("Blood amount: ") + kBloodNames[bloodChoice] + ". " + desc[bloodChoice]);
        return;
    }
    if (item == ItemCrunch) {
        Sfx::SetBoneCrunch(!Sfx::boneCrunch);
        AudioEngine::Play(Sfx::Pick(Sfx::hit[(int)AttackId::BackPunch]), 1, 1, false, 0, 0, 0.3f);
        Say(std::string("Bone crunch on hits: ") + (Sfx::boneCrunch ? "On, a dull bone crack under the heavier hits" : "Off, clean impacts"));
        return;
    }
    if (item == ItemBackground) {
        int n = (int)Sfx::backgrounds.size();
        backgroundIndex = (backgroundIndex + dir + n) % n;
        MenuSound(false);
        PlayBackground(backgroundIndex);
        auto& bg = Sfx::backgrounds[backgroundIndex];
        const RoomIR& room = AudioEngine::CurrentRoom();
        char rt[64]; std::snprintf(rt, sizeof rt, " Echo time %.1f seconds.", room.rt60[3]);
        Say("Background sound: " + bg.name + ". " + bg.description + (room.earlyToLate < 20 ? rt : " Open air, almost no echo.") +
            (lightingChoice == 0 ? std::string(" Lighting: ") + View::LightingName(view.lighting) + "." : ""));
        return;
    }
    if (item == ItemVolume) {
        effectsPercent = std::clamp(effectsPercent + dir * 20, 40, 300);
        AudioEngine::effectsVolume = effectsPercent / 100.0f;
        AudioEngine::Play(Sfx::Pick(Sfx::hit[(int)AttackId::BackPunch]), 1, 1, false, 0, 0, 0.3f);
        Say("Effects volume " + std::to_string(effectsPercent) + " percent");
        return;
    }
    MenuSound(false);
    if (item == ItemDifficulty) { cpu.level = (cpu.level + dir + 3) % 3; Say(std::string("CPU difficulty: ") + kDifficulty[cpu.level]); return; }
    SpeechMode next = (SpeechMode)(((int)Speech::mode + dir + 3) % 3);
    if (next == SpeechMode::Off) { Say("Speech off. Menu sounds still play. Press left or right on this item to turn speech back on."); Speech::mode = next; }
    else { Speech::Silence(); Speech::mode = next; Say(next == SpeechMode::ScreenReader ? "Speech: screen reader" : "Speech: Windows voice"); }
}

void Game::RunDemo(float dt) {
    demoAcc += dt;
    while (demoAcc >= 1.0 / Sim::FPS) {
        demoAcc -= 1.0 / Sim::FPS;
        demo.Step(demoA.Think(demo.s, 0), demoB.Think(demo.s, 1));
        HandleEvents(demo, demoFx, false);
        demoFx.Step(demo.s, 1.0f / Sim::FPS);
        demoFx.TakeNewInjuries();
        if (demo.s.phase == Phase::MatchOver && demo.s.phaseFrame > 180) { demo.NewMatch(); demoA.Reset(); demoB.Reset(); demoFx.Reset(); }
    }
}

void Game::OpenControls(Mode r) {
    controlsReturn = r; controlsIndex = 0; mode = Mode::Controls;
    Say("Controls, " + std::to_string(controlLines.size()) + " lines. Up and down to read, Escape or Circle to go back. " + ItemText(controlLines, 0));
}

void Game::UpdateControls(float dt) {
    if (controlsReturn == Mode::Title) RunDemo(dt);
    if (Navigate(controlsIndex, (int)controlLines.size())) Say(ItemText(controlLines, controlsIndex));
    bool ok = MenuOk();
    bool back = MenuBack() || (ok && controlsIndex == (int)controlLines.size() - 1);
    if (!back && ok) Say(controlLines[controlsIndex]);
    if (back) {
        MenuSound(true);
        mode = controlsReturn;
        if (mode == Mode::Title) Say("Main menu. " + ItemText(MenuItems(), menuIndex));
        else Say(std::string(training ? "Training menu" : "Paused") + ". " + ItemText(PauseItems(), pauseIndex));
    }
}

// ---------------------------------------------------------------------------------------- fight
void Game::StartMatch(bool cpuP2) {
    QuietScene();
    training = false; Stage::Override.reset(); vsCpu = cpuP2; fx.dismember = false; browsing = false; fx.playClip[0] = -1;
    sim.training = false;
    sim.NewMatch(); cpu.Reset(); fx.Reset(); acc = 0; promptTimer = 0; matchMenuShown = false;
    fx.weather.CopySky(demoFx.weather);   // the match starts under the sky the menu was showing
    mode = Mode::Fight;
    view.ResetHud(); view.Announce("", 0, WHITE); view.RebuildFloor();
    int pads = 0; for (int i = 0; i < 4; i++) if (IsGamepadAvailable(i)) pads++;
    if (cpuP2) Say(std::string("Versus CPU, ") + kDifficulty[cpu.level] + ". You are Kaito, starting on the left.");
    else if (pads >= 2) Say("Two players. Controller 1 is Kaito on the left, controller 2 is Vex on the right.");
    else if (pads == 1) Say("Two players. Controller 1 or the W A S D keys is Kaito on the left. Vex on the right uses the arrow keys and number pad.");
    else Say("Two players. W A S D keys are Kaito on the left, arrow keys are Vex on the right.");
}

void Game::StartTraining() {
    QuietScene();
    training = true; Stage::Override = trainingFloor; vsCpu = true; fx.dismember = false; browsing = false; fx.playClip[0] = -1;
    sim.NewTraining(); cpu.Reset(); fx.Reset(); acc = 0; dummyTimer = 0; matchMenuShown = false;
    fx.weather.CopySky(demoFx.weather);
    mode = Mode::Fight;
    view.ResetHud(); view.RebuildFloor();
    view.Announce("TRAINING", 1.2f, { 120, 220, 255, 255 });
    if (Announcer::Has("training")) Announcer::Say("training");
    Say(std::string("Training. You are Kaito on ") + Stage::Name(Stage::SurfaceAt(-1800)) + ", the dummy Vex is to your right. Dummy: " + kDummyNames[(int)dummy] +
        ". Floor: " + FloorName() + ". Escape or Start for the training menu. R or left bumper resets positions and clears the blood. F2 for status.");
}

// motion capture: load the library, find fighting-stance idles for each fighter (guard up, hands still, feet planted)
void Game::SetupMotion() {
    if (!motion.Load("assets/motion")) return;
    std::vector<int> male, female;
    for (int c : motion.Find("box")) if (motion.Info(c).subject != 144) male.push_back(c);
    for (int c = 0; c < motion.Count(); c++) {   // subject 144, a female boxer: her blocks, lunges and punch sequences
        const auto& i = motion.Info(c);
        if (i.subject == 144 && (i.description.find("Block") != std::string::npos || i.description.find("Punch") != std::string::npos || i.description.find("Lunge") != std::string::npos || i.description.find("Figure8") != std::string::npos)) female.push_back(c);
    }
    // the kinds of motion each fighter gets, cut from the recordings: guard idles, footwork forward and back, crouching,
    // and a warm-up (shadow boxing, loosening up) for round intros and the winner
    std::vector<int> squats, warm = male;
    for (int c = 0; c < motion.Count(); c++) {
        const std::string& d = motion.Info(c).description;
        if (d.find("squat") != std::string::npos || d.find("Crouch") != std::string::npos || d.find("crouch") != std::string::npos) squats.push_back(c);
        if (d.find("stretch") != std::string::npos && motion.Info(c).subject == 42) warm.push_back(c);
    }
    MotionLibrary::Filter idle; idle.length = 2.0f; idle.maxLean = 30;
    MotionLibrary::Filter fwd; fwd.length = 1.2f; fwd.minSpeed = 0.25f; fwd.maxSpeed = 1.6f; fwd.dir = 1; fwd.guardDrop = 0.42f; fwd.maxHand = 2.5f; fwd.maxLean = 25;   // footwork, not ducking or swaying back
    MotionLibrary::Filter back = fwd; back.dir = -1;
    MotionLibrary::Filter crouch; crouch.length = 1.0f; crouch.guard = false; crouch.maxHand = 1.5f; crouch.minPelvis = 0.3f; crouch.maxPelvis = 0.68f; crouch.maxSpeed = 0.4f;
    MotionLibrary::Filter warmF; warmF.length = 2.5f; warmF.guard = false; warmF.maxHand = 7.0f; warmF.maxSpeed = 1.0f; warmF.minPelvis = 0.8f; warmF.maxTurn = 2.0f;
    MotionLibrary::Filter idleF = idle; idleF.guardDrop = 0.45f;
    auto pick = [&](const std::vector<int>& own, const std::vector<int>& fallback, const MotionLibrary::Filter& f) { auto s = motion.FindSegments(own, f); return s.empty() ? motion.FindSegments(fallback, f) : s; };
    std::vector<MotionLibrary::Segment> sets[2][5] = {
        { motion.FindSegments(male, idle), motion.FindSegments(male, fwd), motion.FindSegments(male, back), motion.FindSegments(squats, crouch), motion.FindSegments(warm, warmF) },
        { pick(female, male, idleF), pick(female, male, fwd), pick(female, male, back), motion.FindSegments(squats, crouch), pick(female, warm, warmF) } };
    for (FightFx* f : { &fx, &demoFx }) {
        f->motion = &motion;
        for (int p = 0; p < 2; p++) { f->idleMoves[p] = sets[p][0]; f->walkFwd[p] = sets[p][1]; f->walkBack[p] = sets[p][2]; f->crouchIdle[p] = sets[p][3]; f->warmUp[p] = sets[p][4]; }
    }
    for (int p = 0; p < 2; p++) { motionIdles[p] = 0; for (auto& s : sets[p]) motionIdles[p] += (int)s.size(); }
    motionSetInfo = "idle " + std::to_string(sets[0][0].size()) + "/" + std::to_string(sets[1][0].size()) + " forward " + std::to_string(sets[0][1].size()) + "/" + std::to_string(sets[1][1].size()) +
        " back " + std::to_string(sets[0][2].size()) + "/" + std::to_string(sets[1][2].size()) + " crouch " + std::to_string(sets[0][3].size()) + " warmup " + std::to_string(sets[0][4].size()) + "/" + std::to_string(sets[1][4].size());
}

void Game::SayClip(bool interrupt) {
    const auto& c = motion.Info(browseClip);
    char sec[16]; std::snprintf(sec, sizeof sec, "%.0f", c.seconds);
    Say("Clip " + std::to_string(browseClip + 1) + " of " + std::to_string(motion.Count()) + ": " + (c.description.empty() ? std::string("untitled") : c.description) +
        ". " + sec + " seconds, " + c.category + ". Subject " + std::to_string(c.subject) + ", " + c.subjectDescription + ".", interrupt);
}

void Game::StartMotionBrowser() {
    if (!motion.Loaded()) { Say("The motion library is missing: assets, motion, cmu dot motion."); return; }
    dummy = Dummy::Stand;
    StartTraining();
    browsing = true; fx.playClip[0] = browseClip;
    view.Announce("MOTION LIBRARY", 1.4f, { 140, 220, 255, 255 });
    Say("Motion library: " + std::to_string(motion.Count()) + " motion capture recordings of real people from Carnegie Mellon University, played by Kaito. "
        "Left and right for the previous or next clip, up and down to jump to the next kind of motion. Escape or Start for the menu.");
    SayClip(false);
}

// dismemberment test: training against a dummy that stands still, where an uppercut takes the head off
void Game::StartDismemberTest() {
    dummy = Dummy::Stand;
    StartTraining();
    fx.dismember = true;
    view.Announce("DISMEMBERMENT TEST", 1.6f, { 255, 90, 80, 255 });
    Say("Dismemberment test. You are Kaito. Vex stands still to your right; walk toward her and you will hear In range. An uppercut, down and back punch, tears the head off: "
        "the head flies with the blow, the body drops, and both ends of the neck bleed in spurts with the heartbeat. "
        "Other moves hurt as usual. R or left bumper puts everything back. Escape or Start for the menu.");
}

Buttons Game::DummyInput() {
    dummyTimer++;
    const Fighter& me = sim.s.p[1]; const Fighter& you = sim.s.p[0];
    if (fx.dismember) {   // dismemberment test: Vex stands still in a neutral stance; you walk up to her
        int gap = std::abs(me.x - you.x);
        if (!fx.Decapitated(1) && !browsing) {   // a spoken cue as you come into and leave uppercut range
            if (gap <= 760 && !inRangeSaid) { inRangeSaid = true; Say("In range. Down and back punch for the uppercut.", false); }
            else if (gap > 900 && inRangeSaid) { inRangeSaid = false; Say("Out of range.", false); }
        }
        return 0;
    }
    switch (dummy) {
    case Dummy::Crouch: return BtnDown;
    case Dummy::Block: return BtnBlock;
    case Dummy::CrouchBlock: return BtnBlock | BtnDown;
    case Dummy::SmartBlock: {
        bool low = you.state == FState::Attack && you.attack != AttackId::None && Sim::Attack(you.attack).height == Height::Low;
        return (Buttons)(BtnBlock | (low ? BtnDown : 0));
    }
    case Dummy::Jump: return dummyTimer % 75 < 3 ? BtnUp : 0;
    case Dummy::FightBack: return cpu.Think(sim.s, 1);
    case Dummy::AttackHigh: case Dummy::AttackMid: case Dummy::AttackLow: case Dummy::AttackOverhead: case Dummy::AttackMixed: {
        Buttons fwd = you.x > me.x ? BtnRight : BtnLeft;
        if (std::abs(you.x - me.x) > 1050) return fwd;
        if (dummyTimer % 96 != 0) return 0;
        Height h = dummy == Dummy::AttackHigh ? Height::High : dummy == Dummy::AttackMid ? Height::Mid : dummy == Dummy::AttackLow ? Height::Low
                 : dummy == Dummy::AttackOverhead ? Height::Overhead : (Height)(rng() % 4);
        bool alt = R01() < 0.5f;
        switch (h) {
        case Height::High: return alt ? BtnFrontPunch : BtnBackPunch;
        case Height::Mid: return alt ? BtnFrontKick : (Buttons)(BtnDown | BtnFrontPunch);
        case Height::Low: return (Buttons)(BtnDown | (alt ? BtnFrontKick : BtnBackKick));
        default: return (Buttons)(fwd | BtnBackPunch);
        }
    }
    default: return 0;
    }
}

void Game::OpenPause() {
    mode = Mode::Paused; pauseIndex = 0; MenuSound(true);
    Say(std::string(training ? "Training menu" : "Paused") + ". " + ItemText(PauseItems(), 0));
}

void Game::UpdateFight(float dt) {
    if (sim.s.phase == Phase::MatchOver) UpdateMatchOver(dt);
    else if (PauseKey() && smokeFrames < 0) { OpenPause(); return; }
    if (InfoKey()) SpeakStatus();
    if (training && (Pressed({ KEY_R }) || AnyPadPressed(GAMEPAD_BUTTON_LEFT_TRIGGER_1))) ResetTraining();
    if (browsing && motion.Loaded()) {   // left / right: previous / next clip; up / down: previous / next category
        int n = motion.Count(), was = browseClip;
        if (Pressed({ KEY_RIGHT, KEY_D }) || AnyPadPressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT)) browseClip = (browseClip + 1) % n;
        if (Pressed({ KEY_LEFT, KEY_A }) || AnyPadPressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT)) browseClip = (browseClip + n - 1) % n;
        bool down = Pressed({ KEY_DOWN, KEY_S }) || AnyPadPressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN), up = Pressed({ KEY_UP, KEY_W }) || AnyPadPressed(GAMEPAD_BUTTON_LEFT_FACE_UP);
        if (down || up) {
            std::string cat = motion.Info(browseClip).category; int c = browseClip;
            for (int k = 0; k < n; k++) { c = (c + (down ? 1 : n - 1)) % n; if (motion.Info(c).category != cat) break; }
            if (up) { std::string cat2 = motion.Info(c).category; while (motion.Info((c + n - 1) % n).category == cat2 && (c + n - 1) % n != browseClip) c = (c + n - 1) % n; }
            browseClip = c;
        }
        if (browseClip != was) { fx.playClip[0] = browseClip; MenuSound(false); SayClip(); }
    }
    acc += dt;
    bool fresh = true;
    while (acc >= 1.0 / Sim::FPS) {
        acc -= 1.0 / Sim::FPS;
        Buttons p0, p1;
        if (browsing) { p0 = 0; p1 = DummyInput(); }   // Kaito acts out the clip; the arrows choose clips
        else if (training && smokeFrames > 0 && fx.dismember) {   // smoke test: walk up to the dummy and throw an uppercut
            int gap = std::abs(sim.s.p[1].x - sim.s.p[0].x); smokeTick++;
            int ph = smokeTick % 120;   // crouch, then the back punch while crouched (an uppercut), then stand
            p0 = gap > 800 ? (Buttons)BtnRight : ph < 30 ? (Buttons)(BtnDown | (ph == 12 ? BtnBackPunch : 0)) : (Buttons)0;
            if (fx.Decapitated(1)) {   // after the cut: stand, or (walk test) walk over and past the body, jump, walk back, punch
                if (decapTick < 0) decapTick = smokeTick;
                int t = smokeTick - decapTick;
                p0 = 0;
                if (smokeMode == 5)
                    p0 = t < 60 ? 0 : t < 260 ? BtnRight : t == 260 ? (BtnUp | BtnRight) : t < 330 ? 0 : t < 560 ? BtnLeft
                       : t < 650 ? ((t - 560) % 20 == 0 ? BtnFrontPunch : 0) : t == 670 ? BtnUp : t < 700 ? 0 : BtnRight;
                if (smokeMode == 5 && walkShots && (t == 150 || t == 240 || t == 300 || t == 450 || t == 620)) pendingShot = t;
            }
            p1 = DummyInput();
        }
        else if (training && smokeFrames > 0 && smokeMode == 6) { smokeTick++; p0 = (Buttons)((smokeTick / 240) % 2 ? BtnRight : BtnLeft); p1 = DummyInput(); }
        else if (training) { p0 = Keys(0, fresh) | Keys(1, fresh) | AnyPad(fresh); p1 = DummyInput(); }
        else if (vsCpu) { p0 = smokeFrames > 0 ? smokeCpu.Think(sim.s, 0) : (Buttons)(Keys(0, fresh) | Keys(1, fresh) | AnyPad(fresh)); p1 = cpu.Think(sim.s, 1); }
        else { p0 = Keys(0, fresh) | Pad(0, fresh); p1 = Keys(1, fresh) | Pad(1, fresh); }
        fresh = false;
        StepFight(p0, p1);
        if (smokeFrames > 0 && fx.dismember) {   // walk-test measurements: Kaito's path, and how far his torso tilts (a shove or a trip shows)
            BonePose bp[FightFx::BoneCount]; fx.RagdollPose(0, bp);
            const float* q = bp[FightFx::Chest].rot;
            float upY = 1 - 2 * (q[0] * q[0] + q[2] * q[2]), tilt = std::acos(std::clamp(upY, -1.0f, 1.0f)) * 57.3f;
            bool down = sim.s.p[0].state == FState::Crouch || sim.s.p[0].state == FState::Attack || sim.s.p[0].state == FState::Air || sim.s.p[0].state == FState::JumpSquat || sim.s.p[0].state == FState::Land;
            if (!down) { if (fx.Decapitated(1)) tiltAfter = std::max(tiltAfter, tilt); else tiltBefore = std::max(tiltBefore, tilt); }
            {   // the same, by what he was doing: 0 standing, 1 walking forward, 2 walking back (before / after the cut)
                const Fighter& k = sim.s.p[0]; int kind = k.state == FState::Idle ? 0 : k.state == FState::Walk ? (k.vx * k.facing > 0 ? 1 : 2) : -1;
                if (kind >= 0) tiltBy[fx.Decapitated(1) ? 1 : 0][kind] = std::max(tiltBy[fx.Decapitated(1) ? 1 : 0][kind], tilt);
            }
            if (fx.Decapitated(1)) {
                float kx = sim.s.p[0].x * 0.001f, bx = sim.s.p[1].x * 0.001f;
                walkMin = std::min(walkMin, kx - bx); walkMax = std::max(walkMax, kx - bx); bodyAt = bx;
            }
        }
        // dismemberment test: the Sim's dummy is gone once its head is off (no invisible wall where the body stood)
        // dismemberment test: once the head is off, Vex's place in the fight logic is a ghost that lies with her body:
        // no push box and nothing to hit, so Kaito walks over and past the body; he keeps facing it, and the camera
        // frames the two of them as it always does
        sim.ghost[1] = training && fx.dismember && fx.Decapitated(1);
        if (sim.ghost[1]) {
            BonePose bp[FightFx::BoneCount]; fx.RagdollPose(1, bp);
            sim.s.p[1].x = std::clamp((int)(bp[FightFx::Chest].pos.x * 1000), -Sim::StageHalf + 300, Sim::StageHalf - 300);
            sim.s.p[1].y = 0; sim.s.p[1].vx = sim.s.p[1].vy = sim.s.p[1].pushVx = 0;
        }
    }
}

void Game::ResetTraining() {
    QuietScene();
    sim.ResetPositions(); cpu.Reset(); fx.Reset(); view.ResetHud(); MenuSound(true);
    Say("Positions reset, blood cleared");
}

void Game::UpdateMatchOver(float dt) {
    promptTimer += dt;
    if (promptTimer < 2.4f) return;
    std::vector<std::string> items = { "Rematch", "Main menu" };
    if (!matchMenuShown) { matchMenuShown = true; matchIndex = 0; Say(ItemText(items, 0), false); return; }
    if (Navigate(matchIndex, 2)) Say(ItemText(items, matchIndex));
    if (MenuBack()) { MenuSound(true); ToTitle(); return; }
    if (MenuOk()) { MenuSound(true); if (matchIndex == 0) StartMatch(vsCpu); else ToTitle(); }
}

void Game::SpeakStatus() {
    const MatchState& s = sim.s;
    int h0 = s.p[0].health * 100 / Sim::MaxHealth, h1 = s.p[1].health * 100 / Sim::MaxHealth;
    float dist = std::abs(s.p[1].x - s.p[0].x) / 1000.0f;
    const char* range = dist < 1.0f ? "very close" : dist < 1.6f ? "close" : dist < 3 ? "mid range" : "far";
    char buf[512];
    std::snprintf(buf, sizeof buf, "%s Vex is %s, %.1f meters to Kaito's %s. Kaito on %s, Vex on %s.%s",
        training ? (std::string("Training. Dummy: ") + kDummyNames[(int)dummy] + ". Kaito " + std::to_string(h0) + " percent, Vex " + std::to_string(h1) + " percent.").c_str()
                 : ("Kaito " + std::to_string(h0) + " percent. Vex " + std::to_string(h1) + " percent. Time " + std::to_string((s.timer + Sim::FPS - 1) / Sim::FPS) + ".").c_str(),
        range, dist, s.p[1].x > s.p[0].x ? "right" : "left", Stage::Name(Stage::SurfaceAt(s.p[0].x)), Stage::Name(Stage::SurfaceAt(s.p[1].x)),
        training ? "" : (" Rounds: Kaito " + std::to_string(s.p[0].wins) + ", Vex " + std::to_string(s.p[1].wins) + ".").c_str());
    std::string injuries;
    for (int p = 0; p < 2; p++) {
        std::vector<std::string> names;
        for (auto& in : fx.damage[p].injuries) {
            std::string n = InjuryName(fx.anatomy.parts[in.part].tissue, in.type);
            if (!n.empty() && std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
        }
        if (names.empty()) continue;
        injuries += std::string(" ") + (p == 0 ? "Kaito" : "Vex") + " injuries:";
        for (auto& n : names) { std::string l = n; for (char& c : l) c = (char)tolower((unsigned char)c); injuries += " " + l + ","; }
    }
    Say(buf + injuries);
}

void Game::UpdatePause() {
    auto items = PauseItems();
    if (InfoKey()) SpeakStatus();
    if (Navigate(pauseIndex, (int)items.size())) Say(ItemText(PauseItems(), pauseIndex) + (training && IsTrainingSetting(pauseIndex) ? ". Left and right to change." : ""));
    if (PauseKey() || AnyPadPressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT) || Pressed({ KEY_BACKSPACE })) { Resume(); return; }
    if (training && IsTrainingSetting(pauseIndex)) {
        int dir = MenuRight() ? 1 : MenuLeft() ? -1 : 0;
        if (!dir && MenuOk()) dir = 1;
        if (dir) { ChangeTrainingSetting(pauseIndex, dir); return; }
    }
    if (!MenuOk()) return;
    MenuSound(true);
    if (training) {
        switch (pauseIndex) { case 0: Resume(); break; case 4: ResetTraining(); mode = Mode::Fight; acc = 0; break; case 5: OpenControls(Mode::Paused); break; case 6: ToTitle(); break; }
    } else {
        switch (pauseIndex) { case 0: Resume(); break; case 1: StartMatch(vsCpu); break; case 2: OpenControls(Mode::Paused); break; case 3: ToTitle(); break; }
    }
}

void Game::ChangeTrainingSetting(int item, int dir) {
    MenuSound(false);
    if (item == 1) {
        int n = (int)Dummy::Count;
        dummy = (Dummy)(((int)dummy + dir + n) % n); dummyTimer = 0; cpu.Reset();
        Say(std::string("Dummy: ") + kDummyNames[(int)dummy]);
    } else if (item == 3) {
        int cur = trainingFloor ? (int)*trainingFloor + 1 : 0, n = Stage::SurfaceCount + 1;
        int next = (cur + dir + n) % n;
        if (next == 0) trainingFloor.reset(); else trainingFloor = (Surface)(next - 1);
        Stage::Override = trainingFloor;
        view.RebuildFloor();
        Say("Floor: " + FloorName());
        Surface s = Stage::SurfaceAt(sim.s.p[0].x);
        AudioEngine::Play(Sfx::Pick(Sfx::Steps(footwear[0], (int)s)), kStepGain[(int)s], 1, true, M(sim.s.p[0].x), 0, 0.1f, false, 0, 0, false, 0.02f);
    } else {
        sim.trainingRefill = !sim.trainingRefill;
        Say(std::string("Health refill: ") + (sim.trainingRefill ? "On" : "Off"));
    }
}

void Game::ToTitle() {
    QuietScene();
    mode = Mode::Title; training = false; Stage::Override.reset(); menuIndex = 0; acc = 0; matchMenuShown = false; browsing = false; fx.playClip[0] = -1;
    view.Announce("", 0, WHITE); view.RebuildFloor();
    Say("Main menu. " + ItemText(MenuItems(), menuIndex));
}

// ---------------------------------------------------------------------------------------- sound test
void Game::BuildSoundTest() {
    tests.clear();
    for (int i = 0; i < (int)Sfx::backgrounds.size(); i++)
        tests.push_back({ "Backgrounds", Sfx::backgrounds[i].name + ". " + Sfx::backgrounds[i].description, [this, i] {
            PlayBackground(i); bellTimer = 1.5f; if (Sfx::backgrounds[i].key == "arena") After(2.5f, [this] { CrowdReact(); }); } });
    for (int a = 1; a < (int)AttackId::Count; a++) {
        const AttackData& d = Sim::Attack((AttackId)a);
        tests.push_back({ "Attacks", Cap(d.name) + ", " + Sim::HeightName(d.height) + ": wind-up and swing, hit, standing block, crouching block", [this, a] {
            const AttackData& d = Sim::Attack((AttackId)a); int st = (int)Surface::Stone;
            if (d.height == Height::Low) AudioEngine::Play(Sfx::Pick(Sfx::Steps(footwear[0], st)), kStepGain[st] * 0.8f, 1, true, 0, 0, 0.1f, false, 0, 0, false, 0.02f);
            After(0.15f, [a] { AudioEngine::Play(Sfx::Pick(Sfx::swingBy[a]), 0.55f, 1, true, 0, 0, 0.12f, false, 0, 0, false, 1.3f); });
            After(0.55f, [a] { AudioEngine::Play(Sfx::Pick(Sfx::hit[a]), Sim::Attack((AttackId)a).heavy ? 1.0f : 0.85f, 1, true, 0, 0, 0.3f, false, 0, 0, false, 1.4f); });
            After(1.35f, [a] { AudioEngine::Play(Sfx::Pick(Sfx::blockBy[a]), 0.85f, 1, true, 0, 0, 0.3f, false, 0, 0, false, 1.3f); });
            After(2.05f, [a] { AudioEngine::Play(Sfx::Pick(Sfx::crouchBlockBy[a]), 0.85f, 1, true, 0, 0, 0.3f, false, 0, 0, false, 0.9f); }); } });
    }
    for (int s = 0; s < Stage::SurfaceCount; s++)
        tests.push_back({ "Footsteps", Cap(Stage::Name((Surface)s)) + ": six steps walking left to right, a jump landing, then a body fall", [this, s] {
            for (int k = 0; k < 6; k++) { float x = -2.5f + k; After(k * 0.42f, [this, s, x] { AudioEngine::Play(Sfx::Pick(Sfx::Steps(footwear[0], s)), kStepGain[s] * StepLevel(), StepPitch(0), true, x, 0, 0.1f, false, 0, 0, false, 0.02f); }); }
            After(2.9f, [this, s] { AudioEngine::Play(Sfx::Pick(Sfx::Lands(footwear[0], s)), 0.8f, 1, true, 2.5f, 0, 0.1f, false, 0, 0, false, 0.02f); });
            After(3.9f, [s] { AudioEngine::Play(Sfx::Pick(Sfx::fallOn[s]), 1, 1, true, 2.5f, 0, 0.3f, false, 0, 0, false, 0.1f); }); } });
    tests.push_back({ "Fight sounds", "Knockout", [] { AudioEngine::Play(Sfx::ko, 1, 1, false, 0, 0, 0.35f); } });
    tests.push_back({ "Fight sounds", "Round start gong", [] { AudioEngine::Play(Sfx::bellRound, 0.75f, 1, false, 0, 0, 0.35f); } });
    tests.push_back({ "Fight sounds", "Final round gong", [] { AudioEngine::Play(Sfx::bellFinal, 0.75f, 1, false, 0, 0, 0.35f); } });
    tests.push_back({ "Fight sounds", "Match won gong", [] { AudioEngine::Play(Sfx::matchGong, 0.7f, 1, false, 0, 0, 0.35f); } });
    tests.push_back({ "Fight sounds", "Training health refill", [] { AudioEngine::Play(Sfx::refill, 0.6f, 1, false, 0, 0, 0.15f); } });
    const char* lines[] = { "title", "welcome", "press_start", "round_1", "round_2", "round_3", "final_round", "fight", "ko", "time", "you_win", "you_lose", "perfect" };
    for (const char* l : lines)
        tests.push_back({ "Announcer", l, [this, l] { if (Announcer::Has(l)) Announcer::Say(l); else Say("This announcer line has not been generated yet. Run make AI announcer in the tools folder."); } });
    tests.push_back({ "Menu sounds", "Menu move", [] { AudioEngine::Play(Sfx::menuMove, 0.8f, 1, false, 0, 0, 0.05f); } });
    tests.push_back({ "Menu sounds", "Menu select", [] { AudioEngine::Play(Sfx::menuSelect, 0.8f, 1, false, 0, 0, 0.05f); } });
    // every recording in the sound library (type a letter to jump to titles starting with it)
    for (const auto& e : SoundLibrary::Entries()) {
        std::string id = e.id, title = Cap(e.title);
        tests.push_back({ "Sound library", title, [this, id] {
            if (libVoice) AudioEngine::StopVoice(libVoice);
            BufPtr l, r;
            if (SoundLibrary::Stereo(id, l, r)) libVoice = AudioEngine::PlayStereo(l, r, 0.8f, false, 0.0f, 0.1f, false);
        } });
    }
}

std::string Game::TestText(int i) {
    bool first = i == 0 || tests[i - 1].cat != tests[i].cat;
    return (first ? tests[i].cat + ". " : "") + tests[i].name + ", " + std::to_string(i + 1) + " of " + std::to_string(tests.size());
}

void Game::OpenSoundTest() {
    if (tests.empty()) BuildSoundTest();
    mode = Mode::SoundTest; testIndex = 0;
    Say("Sound test, " + std::to_string(tests.size()) + " sounds. Up and down to choose, left and right to jump between groups, Enter to play, Escape to go back. " + TestText(0));
}

void Game::UpdateSoundTest(float dt) {
    RunDemo(dt);
    if (Navigate(testIndex, (int)tests.size())) Say(TestText(testIndex));
    int jump = MenuRight() ? 1 : MenuLeft() ? -1 : 0;
    if (jump) {
        std::string cat = tests[testIndex].cat; int i = testIndex, n = (int)tests.size();
        if (jump > 0) { while (i < n && tests[i].cat == cat) i++; if (i >= n) i = 0; }
        else { while (i > 0 && tests[i - 1].cat == cat) i--; i = i == 0 ? n - 1 : i - 1; std::string prev = tests[i].cat; while (i > 0 && tests[i - 1].cat == prev) i--; }
        testIndex = i; MenuSound(false); Say(TestText(testIndex));
    }
    // a letter key jumps to the next sound in this group whose name starts with that letter
    for (int ch = GetCharPressed(); ch > 0; ch = GetCharPressed()) {
        if (!isalnum(ch)) continue;
        std::string cat = tests[testIndex].cat; int n = (int)tests.size();
        for (int k = 1; k < n; k++) {
            int i = (testIndex + k) % n;
            if (tests[i].cat == cat && !tests[i].name.empty() && tolower((unsigned char)tests[i].name[0]) == tolower(ch)) { testIndex = i; MenuSound(false); Say(TestText(testIndex)); break; }
        }
    }
    if (MenuOk()) { scheduled.clear(); tests[testIndex].play(); }
    if (MenuBack()) { scheduled.clear(); if (libVoice) { AudioEngine::StopVoice(libVoice); libVoice = 0; } MenuSound(true); PlayBackground(backgroundIndex); mode = Mode::Title; Say("Main menu. " + ItemText(MenuItems(), menuIndex)); }
}

// ---------------------------------------------------------------------------------------- drawing
void Game::DrawStartScreen() {
    int w = GetScreenWidth(), h = GetScreenHeight();
    float u = view.UiScale();
    DrawRectangleGradientV(0, 0, w, h, { 0, 0, 0, 120 }, { 0, 0, 0, 220 });
    std::string title = Name(); for (char& c : title) c = (char)toupper((unsigned char)c);
    float pulse = 0.5f + 0.5f * std::sin(startClock * 3.2f);
    view.Text(title, w / 2.0f, h * 0.26f, 190, { 255, 236, 210, 255 }, 0.5f);
    view.Text("WELCOME", w / 2.0f, h * 0.26f - 70 * u, 44, { 255, 140, 90, (unsigned char)(std::min(1.0f, startClock) * 255) }, 0.5f);
    view.Text("PRESS START", w / 2.0f, h * 0.68f, 64, { 255, 255, 255, (unsigned char)(90 + pulse * 165) }, 0.5f);
    view.Text("Enter / Options / Start", w / 2.0f, h * 0.68f + 80 * u, 28, { 220, 220, 230, 170 }, 0.5f);
}

void Game::DrawTitleOverlay() {
    int w = GetScreenWidth(), h = GetScreenHeight();
    float u = view.UiScale(), x = 110 * u;
    DrawRectangleGradientH(0, 0, (int)(w * 0.6f), h, { 0, 0, 0, 200 }, { 0, 0, 0, 0 });
    std::string title = Name(); for (char& c : title) c = (char)toupper((unsigned char)c);
    view.Text(title, x, 110 * u, 130, { 255, 236, 210, 255 });
    view.Text("ALPHA 1.0  -  C++ ENGINE", x + 6 * u, 250 * u, 30, { 255, 120, 80, 255 });
    if (mode == Mode::Controls) { DrawControls(false); return; }
    if (mode == Mode::SoundTest) { DrawSoundTest(); return; }
    auto items = MenuItems();
    for (int i = 0; i < (int)items.size(); i++) {
        bool sel = i == menuIndex;
        float y = 310 * u + i * 52 * u;
        if (sel) DrawRectangleGradientH((int)(x - 30 * u), (int)(y - 5 * u), (int)(700 * u), (int)(48 * u), { 200, 50, 40, 200 }, { 200, 50, 40, 0 });
        view.Text(IsSetting(i) ? "<  " + items[i] + "  >" : items[i], x, y, 38, sel ? WHITE : Color{ 200, 200, 210, 220 });
    }
    view.Text("Arrows / D-pad / stick to choose    Enter / Cross to select    Esc / Circle back    F1: controls", x, h - 70 * u, 24, { 220, 220, 230, 180 });
}

void Game::DrawControls(bool overlay) {
    int w = GetScreenWidth(), h = GetScreenHeight();
    float u = view.UiScale(), x = 110 * u, top = overlay ? 130 * u : 330 * u, line = 52 * u;
    if (overlay) { DrawRectangle(0, 0, w, h, { 0, 0, 0, 200 }); view.Text("CONTROLS", x, 40 * u, 64, WHITE); }
    int visible = std::max(3, (int)((h - top - 60 * u) / line));
    int n = (int)controlLines.size();
    int start = std::clamp(controlsIndex - visible / 2, 0, std::max(0, n - visible));
    size_t maxChars = (size_t)(w * 0.85f / (13.5f * u));
    for (int k = 0; k < visible && start + k < n; k++) {
        int i = start + k; bool sel = i == controlsIndex; float y = top + k * line;
        if (sel) DrawRectangleGradientH((int)(x - 20 * u), (int)(y - 4 * u), (int)(w * 0.85f), (int)(line - 4 * u), { 200, 50, 40, 190 }, { 200, 50, 40, 0 });
        std::string t = controlLines[i]; if (t.size() > maxChars) t = t.substr(0, std::max<size_t>(10, maxChars - 3)) + "...";
        view.Text(t, x, y, 26, sel ? WHITE : Color{ 215, 215, 225, 220 });
    }
}

void Game::DrawSoundTest() {
    int w = GetScreenWidth(), h = GetScreenHeight();
    float u = view.UiScale(), x = 110 * u, top = 360 * u, line = 46 * u;
    view.Text("SOUND TEST  -  " + tests[testIndex].cat, x, 300 * u, 34, { 120, 220, 255, 255 });
    int visible = std::max(3, (int)((h - top - 80 * u) / line)), n = (int)tests.size();
    int start = std::clamp(testIndex - visible / 2, 0, std::max(0, n - visible));
    size_t maxChars = (size_t)(w * 0.85f / (12.5f * u));
    for (int k = 0; k < visible && start + k < n; k++) {
        int i = start + k; bool sel = i == testIndex; float y = top + k * line;
        if (sel) DrawRectangleGradientH((int)(x - 20 * u), (int)(y - 4 * u), (int)(w * 0.85f), (int)(line - 4 * u), { 200, 50, 40, 190 }, { 200, 50, 40, 0 });
        std::string t = tests[i].cat + ": " + tests[i].name; if (t.size() > maxChars) t = t.substr(0, std::max<size_t>(10, maxChars - 3)) + "...";
        view.Text(t, x, y, 24, sel ? WHITE : Color{ 215, 215, 225, 220 });
    }
    view.Text("Up / Down choose    Left / Right change group    Enter play    Esc back", x, h - 60 * u, 24, { 220, 220, 230, 180 });
}

void Game::DrawPause() {
    int w = GetScreenWidth(), h = GetScreenHeight();
    float u = view.UiScale();
    DrawRectangle(0, 0, w, h, { 0, 0, 0, 150 });
    view.Text(training ? "TRAINING" : "PAUSED", w / 2.0f, h * 0.16f, 110, WHITE, 0.5f);
    auto items = PauseItems();
    for (int i = 0; i < (int)items.size(); i++) {
        bool sel = i == pauseIndex; float y = h * 0.34f + i * 66 * u;
        if (sel) DrawRectangle((int)(w / 2.0f - 340 * u), (int)(y - 6 * u), (int)(680 * u), (int)(58 * u), { 200, 50, 40, 190 });
        view.Text(training && IsTrainingSetting(i) ? "<  " + items[i] + "  >" : items[i], w / 2.0f, y, 42, sel ? WHITE : Color{ 200, 200, 210, 220 }, 0.5f);
    }
}

void Game::DrawMatchMenu() {
    int w = GetScreenWidth(), h = GetScreenHeight();
    float u = view.UiScale();
    const char* items[] = { "Rematch", "Main menu" };
    for (int i = 0; i < 2; i++) {
        bool sel = i == matchIndex; float y = h * 0.66f + i * 68 * u;
        if (sel) DrawRectangle((int)(w / 2.0f - 220 * u), (int)(y - 6 * u), (int)(440 * u), (int)(60 * u), { 200, 50, 40, 200 });
        view.Text(items[i], w / 2.0f, y, 46, sel ? WHITE : Color{ 210, 210, 220, 230 }, 0.5f);
    }
}

// ---------------------------------------------------------------------------------------- main loop
void LoadingFrame(float p, const char* what) {
    BeginDrawing();
    ClearBackground({ 8, 8, 12, 255 });
    int w = GetScreenWidth(), h = GetScreenHeight();
    DrawText("LOADING", w / 2 - MeasureText("LOADING", 40) / 2, h / 2 - 60, 40, RAYWHITE);
    DrawRectangle(w / 4, h / 2, w / 2, 12, { 40, 40, 50, 255 });
    DrawRectangle(w / 4, h / 2, (int)(w / 2 * p), 12, { 220, 70, 50, 255 });
    std::string t = std::string("4K scanned materials: ") + what;
    DrawText(t.c_str(), w / 2 - MeasureText(t.c_str(), 20) / 2, h / 2 + 30, 20, GRAY);
    EndDrawing();
}

int Game::Run(int argc, char** argv) {
    bool shots = true;
    std::optional<Surface> smokeFloor; std::string smokeBackground;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--smoke-test") smokeFrames = 2100;
        if (a == "--no-shots") shots = false;
        if (a == "--dismember") smokeMode = 1;
        if (a == "--dismember-reset") smokeMode = 3;
        if (a == "--dismember-quit") smokeMode = 4;
        if (a == "--dismember-walk") smokeMode = 5;
        if (a == "--walk-far") smokeMode = 6;
        if (a == "--no-walk-shots") walkShots = false;
        if (a == "--blood" && i + 1 < argc) { bloodChoice = std::clamp(atoi(argv[++i]), 0, 2); fx.goreScale = demoFx.goreScale = kBloodScale[bloodChoice]; }   // training, no decapitation: walk far away from the dummy and back (frame-rate reference)
        if (a == "--motion" && i + 1 < argc) { smokeMode = 2; browseClip = atoi(argv[++i]); }
        if (a == "--wear" && i + 1 < argc) { footwear[0] = footwear[1] = std::clamp(atoi(argv[++i]), 0, Sfx::FootwearCount - 1); }
        if (a == "--no-rt") view.rayTracing = false;
        if (a == "--closeup" && i + 1 < argc) view.closeup = std::clamp(atoi(argv[++i]), 0, 3);
        if (a == "--floor" && i + 1 < argc) {   // smoke test on one floor material, e.g. --floor water
            std::string f = argv[++i];
            for (int s = 0; s < Stage::SurfaceCount; s++) if (f == Stage::Name((Surface)s) || (f == "water" && (Surface)s == Surface::Water)) smokeFloor = (Surface)s;
        }
        if (a == "--background" && i + 1 < argc) smokeBackground = argv[++i];
        if (a == "--stage" && i + 1 < argc) { std::string s = argv[++i]; stageChoice = s == "beach" ? Stage::Beach : s == "temple" ? Stage::Temple : s == "cliff" ? Stage::Cliff : Stage::Courtyard; }
        if (a == "--weather" && i + 1 < argc) { std::string wv = argv[++i]; const char* k[] = { "changing", "clear", "fair", "overcast", "rain", "storm", "fog" }; for (int n = 0; n < 7; n++) if (wv == k[n]) weatherChoice = n; }
        if (a == "--lighting" && i + 1 < argc) { std::string l = argv[++i]; for (int k = 0; k < View::LightingCount(); k++) if (l == View::LightingName(k)) lightingChoice = k + 1; }
    }
    for (int p = 0; p < 2; p++) view.footwear[p] = fx.footwear[p] = demoFx.footwear[p] = footwear[p];
    ChangeDirectory(GetApplicationDirectory());   // assets sit next to the exe
    cfg = GameConfig::Load("assets/game.ini");
    BuildControls();

    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT | FLAG_WINDOW_RESIZABLE);   // GLFW already makes the window DPI-aware: render 1:1 at native resolution
    SetTraceLogLevel(LOG_WARNING);
    InitWindow(1600, 900, cfg.name.c_str());
    int mon = GetCurrentMonitor(), sw = GetMonitorWidth(mon), sh = GetMonitorHeight(mon);
    if (sw > 0 && sh > 0) {
        int w = (int)(sw * 0.85f), h = (int)(w * 9 / 16.0f);
        if (h > sh * 0.85f) { h = (int)(sh * 0.85f); w = (int)(h * 16 / 9.0f); }
        SetWindowSize(w, h); SetWindowPosition((sw - w) / 2, (sh - h) / 2);
    }
    SetExitKey(KEY_NULL);
    SetTargetFPS(GetMonitorRefreshRate(mon) > 0 ? GetMonitorRefreshRate(mon) : 60);

    Speech::Init(L"assets\\native\\nvdaControllerClient.dll");
    if (smokeFrames > 0) { Speech::enabled = false; AudioEngine::masterVolume = 0; }
    Say("Loading " + cfg.name);
    LoadingFrame(0, "sound");
    Sfx::Build("assets/sfx");
    LoadingFrame(0.05f, "motion capture");
    SetupMotion();
    AudioEngine::Start();
    AudioEngine::effectsVolume = effectsPercent / 100.0f;
    Announcer::Load("assets/announcer", cfg.name);
    fx.Init("assets/anatomy/anatomy.txt");
    demoFx.Init("assets/anatomy/anatomy.txt");
    view.Load("assets", LoadingFrame);
    double loadSeconds = GetTime();
    double fightStart = 0; int fightFrame0 = 0;
    ApplyStage();   // the chosen stage brings its own ambience, acoustics and lighting
    for (size_t b = 0; b < Sfx::backgrounds.size(); b++) if (Sfx::backgrounds[b].key == smokeBackground) { backgroundIndex = (int)b; PlayBackground(backgroundIndex); }
    demo.NewMatch();

    // start screen: the announcer welcomes you and calls the name, then asks you to press start
    titleVoice.Begin();
    if (Announcer::lineCount > 0) SayLater("Press Enter, or Start on a controller.", 6.0f);
    else SayLater("Welcome to " + cfg.name + ". Press Enter, or Start on a controller.", 0.9f);
    if (Announcer::lineCount > 0 && Announcer::stale) SayLater("Welcome to " + cfg.name + ". Note: the announcer was recorded for a different game name. Run make AI announcer in the tools folder. Press Enter or Start.", 6.0f);

    while (!WindowShouldClose()) {
        float dt = std::min(GetFrameTime(), 0.1f);
        clock += dt; frameNo++;
        if (IsKeyPressed(KEY_F11) || (IsKeyDown(KEY_LEFT_ALT) && IsKeyPressed(KEY_ENTER))) {
            ToggleBorderlessWindowed();
            Say(IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) ? "Full screen" : "Windowed");
        }
        UpdatePadNav(dt);
        CheckControllers();
        if (IsKeyPressed(KEY_F1)) Say(AllControls());
        if (mode != Mode::Fight && mode != Mode::Paused && mode != Mode::Start && InfoKey()) Say(AllControls());
        if (!pendingSpeech.empty() && (pendingTimer -= dt) <= 0) { Say(pendingSpeech, false); pendingSpeech.clear(); }

        // smoke test: drive the game by itself, take screenshots, then quit
        if (smokeFrames > 0) {
            if (frameNo == 200 && mode == Mode::Start) { titleVoice.Stop(); mode = Mode::Title; }
            if (frameNo == 330 && (smokeMode == 1 || smokeMode == 3 || smokeMode == 4 || smokeMode == 5)) { StartDismemberTest(); fightStart = GetTime(); fightFrame0 = frameNo; }
            else if (frameNo == 330 && smokeMode == 6) { dummy = Dummy::Stand; StartTraining(); fightStart = GetTime(); fightFrame0 = frameNo; }
            else if (frameNo == 330 && smokeMode == 2) { StartMotionBrowser(); fightStart = GetTime(); fightFrame0 = frameNo; }
            else if (frameNo == 330) { StartMatch(true); if (smokeFloor) Stage::Override = smokeFloor; fightStart = GetTime(); fightFrame0 = frameNo; }
            if (frameNo == 1600 && smokeMode == 3) ResetTraining();      // smoke test: reset after the cut
            if (frameNo == 1600 && smokeMode == 4) ToTitle();            // smoke test: back to the title after the cut
            if (frameNo == 1750 && smokeMode == 4) StartMatch(true);     // then a normal match
        }

        bool quit = false;
        switch (mode) {
        case Mode::Start: UpdateStart(dt); break;
        case Mode::Title: quit = UpdateTitle(dt); break;
        case Mode::Controls: UpdateControls(dt); break;
        case Mode::Fight: { double t0 = GetTime(); UpdateFight(dt); msUpdate += (GetTime() - t0) * 1000; msFrames++; double now = GetTime(), real = lastFrameAt > 0 ? now - lastFrameAt : 0; lastFrameAt = now; if (fx.Decapitated(1)) { postFrames++; postTime += real; } else { preFrames++; preTime += real; } break; }
        case Mode::Paused: UpdatePause(); break;
        case Mode::SoundTest: UpdateSoundTest(dt); break;
        }
        if (quit) break;
        for (size_t i = 0; i < scheduled.size();) {
            if (scheduled[i].at <= clock) { auto f = std::move(scheduled[i].fn); scheduled.erase(scheduled.begin() + i); f(); }
            else i++;
        }
        AmbientExtras(dt);

        bool inMatch = mode == Mode::Fight || mode == Mode::Paused || (mode == Mode::Controls && controlsReturn == Mode::Paused);
        MatchState browseState;   // the motion browser: the camera follows Kaito wherever the clip takes him
        if (false) {   // (the decapitation no longer changes the camera: the ghost lies with the body)
            browseState = sim.s; BonePose bp[FightFx::BoneCount]; fx.RagdollPose(1, bp);
            browseState.p[1].x = (int)(bp[FightFx::Chest].pos.x * 1000);
        }
        if (browsing && inMatch) {
            browseState = sim.s; BonePose bp[FightFx::BoneCount]; fx.RagdollPose(0, bp);
            browseState.p[0].x = (int)(bp[FightFx::Pelvis].pos.x * 1000); browseState.p[1].x = browseState.p[0].x + 1400;
        }
        const MatchState& shown = inMatch && browsing ? browseState : inMatch ? sim.s : demo.s;
        view.aftermath = false;   // the camera behaves the same after a decapitation as before it
        const FightFx& shownFx = inMatch ? fx : demoFx;
        view.SetTraining(training && inMatch, training ? std::string("Dummy: ") + kDummyNames[(int)dummy] + "    Refill: " + (sim.trainingRefill ? "On" : "Off") + "    R / L1 reset    Esc / Options menu" : "");
        view.Update(shown, mode == Mode::Paused ? 0 : dt, !inMatch);
        WeatherSounds(shownFx, mode == Mode::Paused ? 0 : dt);
        PlaySceneSounds();
        AudioEngine::listenerX = view.cameraX;

        BeginDrawing();
        ClearBackground(BLACK);
        { double t0 = GetTime(); view.Draw(shown, shownFx, kLooks, !inMatch); if (inMatch) msDraw += (GetTime() - t0) * 1000; }
        if (!inMatch) {
            if (mode == Mode::Start) DrawStartScreen(); else DrawTitleOverlay();
        } else {
            view.DrawHud(sim.s, fx, kLooks, vsCpu && !training);
            if (mode == Mode::Fight && matchMenuShown) DrawMatchMenu();
            if (mode == Mode::Paused) DrawPause();
            if (mode == Mode::Controls) DrawControls(true);
        }
        EndDrawing();

        if (smokeFrames > 0 && shots) {
            if (frameNo == 120) TakeScreenshot("shot-start.png");
            if (frameNo == 260) TakeScreenshot("shot-menu.png");
            if (frameNo == 700 || frameNo == 1100 || frameNo == 1500 || frameNo == 2000) TakeScreenshot(TextFormat("shot-fight-%d.png", frameNo));
            if (pendingShot >= 0) { TakeScreenshot(TextFormat("shot-walk-%d.png", pendingShot)); pendingShot = -1; }
        }
        if (smokeFrames > 0 && --smokeFrames == 0) {
            FILE* f = nullptr;
            if (fopen_s(&f, "smoke-report.txt", "w") == 0 && f) {
                std::fprintf(f, "loadSeconds=%.1f fightFps=%.1f monitorHz=%d ", loadSeconds, (frameNo - fightFrame0) / std::max(0.001, GetTime() - fightStart), GetMonitorRefreshRate(GetCurrentMonitor()));
                std::fprintf(f, "frames=%d fps=%d window=%dx%d sfxFiles=%d announcerLines=%d anatomyParts=%zu hits0=%d decals=%zu droplets=%zu injuries=%zu/%zu health=%d/%d phase=%d\n",
                    frameNo, GetFPS(), GetScreenWidth(), GetScreenHeight(), Sfx::loadedFiles, Announcer::lineCount, fx.anatomy.parts.size(), fx.dropletsSpawned,
                    fx.decals.size(), fx.droplets.size(), fx.damage[0].injuries.size(), fx.damage[1].injuries.size(), sim.s.p[0].health, sim.s.p[1].health, (int)sim.s.phase);
                std::fprintf(f, "sky=%s cloudCover=%.2f cloudDark=%.2f fog=%.2f strikes=%d prints=%d bodyMarks=%d\n", WeatherSim::SkyName(fx.weather.state),
                    fx.weather.cloudCover, fx.weather.cloudDark, fx.weather.fog, fx.weather.strikes, fx.ground.prints, fx.ground.bodyMarks);
                std::fprintf(f, "motionClips=%d segments=%d/%d (%s) bloodFilmMl=%.0f soakedMl=%.0f poolM2=%.3f lostMl=%.0f/%.0f decapitated=%d/%d footwear=%s/%s gore=%zu\n", motion.Count(), motionIdles[0], motionIdles[1], motionSetInfo.c_str(), fx.film.bloodVolume * 1e6, fx.film.soakedVolume * 1e6, fx.film.wetArea, fx.bloodLost[0], fx.bloodLost[1], fx.Decapitated(0) ? 1 : 0, fx.Decapitated(1) ? 1 : 0,
                    Sfx::FootwearName(footwear[0]), Sfx::FootwearName(footwear[1]), Sfx::goreSplat.size());
                std::fprintf(f, "walkTest: decapitated=%d ghost=%d body at %.2f m; Kaito went %.2f m left and %.2f m right of it; crossed both ways=%d; torso tilt standing/walking: before %.0f deg, after %.0f deg\n",
                    fx.Decapitated(1) ? 1 : 0, sim.ghost[1] ? 1 : 0, bodyAt, walkMin < 1e8f ? -walkMin : 0.0f, walkMax > -1e8f ? walkMax : 0.0f, (walkMin < -0.6f && walkMax > 0.6f) ? 1 : 0, tiltBefore, tiltAfter);
                std::fprintf(f, "tilt by state before (stand %.0f fwd %.0f back %.0f) after (stand %.0f fwd %.0f back %.0f)\n", tiltBy[0][0], tiltBy[0][1], tiltBy[0][2], tiltBy[1][0], tiltBy[1][1], tiltBy[1][2]);
                std::fprintf(f, "frame time: update %.2f ms, draw %.2f ms (average over %d frames); fps before the cut %.1f, after %.1f\n", msUpdate / std::max(1, msFrames), msDraw / std::max(1, msFrames), msFrames, preFrames / std::max(0.001, preTime), postFrames / std::max(0.001, postTime));
                std::fprintf(f, "audioVoices=%d peakVoices=%d stolen=%d limiterDb=%.1f\n", AudioEngine::ActiveVoices(), AudioEngine::PeakVoices(), AudioEngine::StolenVoices(), 20 * std::log10(std::max(AudioEngine::MinLimiterGain(), 1e-4f)));
                std::fprintf(f, "shadersOk=%d ", view.ShadersOk() ? 1 : 0);
                std::fprintf(f, "rayTracing=%d weather=%d wetness=%.2f snowCover=%.2f rainHits=%d/%d/%d waterCells=%dx%d waterDrops=%d waterSplashes=%d bloodInWater=%d maxWave=%.4f buoyancyN=%.0f\n",
                    view.rayTracing ? 1 : 0, fx.weather.kind, fx.weather.wetness, fx.weather.snowCover, fx.weather.hitGround, fx.weather.hitBodies, fx.weather.hitWater,
                    fx.water.nx, fx.water.nz, fx.water.drops, fx.water.splashes, fx.bloodInWater, fx.water.MaxWave(), fx.buoyancyN);
                fclose(f);
            }
            break;
        }
    }
    AudioEngine::Stop();
    Speech::Shutdown();
    view.Unload();
    CloseWindow();
    return 0;
}

} // namespace

namespace ic { void InstallCrashLog(); }

int main(int argc, char** argv) {
    ic::InstallCrashLog();
    try { Game g; return g.Run(argc, argv); }
    catch (const std::exception& e) {
        FILE* f = nullptr;
        if (fopen_s(&f, "IronCourt-crash.txt", "w") == 0 && f) { std::fprintf(f, "%s\n", e.what()); fclose(f); }
        return 1;
    }
}
