using System.Numerics;
using Raylib_cs;
using static Raylib_cs.Raylib;

namespace IronCourt;

public static class Program
{
    [STAThread]
    public static void Main(string[] args)
    {
        if (args.Length >= 3 && args[0] == "--bake-steps")
        {
            File.WriteAllText(Path.Combine(args[2], "bake-report.txt"), Sfx.Bake(args[1], args[2]));
            return;
        }
        try { new Game().Run(args); }
        catch (Exception ex)
        {
            try
            {
                string log = Path.Combine(AppContext.BaseDirectory, "IronCourt-crash.txt");
                File.WriteAllText(log, ex.ToString());
            }
            catch { }
            throw;
        }
    }
}

enum Mode { Title, Controls, Fight, Paused, SoundTest }
enum Dummy { Stand, Crouch, Block, CrouchBlock, SmartBlock, Jump, AttackHigh, AttackMid, AttackLow, AttackOverhead, AttackMixed, FightBack }

public sealed class Game
{
    readonly Sim sim = new();
    readonly Sim demo = new();
    readonly CpuBrain cpu = new();
    readonly CpuBrain demoA = new(), demoB = new(), smokeCpu = new();
    readonly Renderer view = new();
    Mode mode = Mode.Title;
    Mode controlsReturn = Mode.Title;
    bool vsCpu = true;
    bool training;
    Dummy dummy = Dummy.Stand;
    int dummyTimer;
    int menuIndex, pauseIndex, controlsIndex, matchIndex;
    bool matchMenuShown;
    double acc;
    float promptTimer;
    float bellTimer = 20f;
    readonly Random rng = new();
    int smokeTestFrames = -1;
    string pendingSpeech; float pendingSpeechTimer;
    AttackId lastHitAttack;
    double viewLoadMs, startupMs;

    static readonly string[] Difficulty = { "Easy", "Normal", "Hard" };
    static readonly string[] DummyNames =
    {
        "Stand still", "Crouch", "Standing block", "Crouching block", "Block correctly", "Jump",
        "Attack high", "Attack mid", "Attack low", "Attack overhead", "Attack mixed heights", "Fight back",
    };

    readonly Look[] looks =
    {
        new Look { Name = "KAITO", Gi = new Color(176, 28, 34, 255), GiDark = new Color(120, 18, 24, 255), Skin = new Color(226, 176, 136, 255),
                   Hair = new Color(28, 22, 20, 255), Band = new Color(235, 235, 235, 255), Hands = new Color(235, 230, 220, 255),
                   Feet = new Color(30, 28, 28, 255), Accent = new Color(20, 18, 18, 255) },
        new Look { Name = "VEX", Gi = new Color(34, 72, 170, 255), GiDark = new Color(22, 46, 116, 255), Skin = new Color(180, 124, 92, 255),
                   Hair = new Color(210, 205, 200, 255), Band = new Color(230, 180, 50, 255), Hands = new Color(30, 30, 34, 255),
                   Feet = new Color(30, 28, 28, 255), Accent = new Color(230, 180, 50, 255) },
    };

    const int ItemVsCpu = 0, ItemTwoPlayers = 1, ItemTraining = 2, ItemBackground = 3, ItemDifficulty = 4, ItemSpeech = 5, ItemVolume = 6,
              ItemCrunch = 7, ItemSoundTest = 8, ItemControls = 9, ItemCredits = 10, ItemQuit = 11;
    int effectsPercent = 180;
    string[] MenuItems => new[]
    {
        "Versus CPU", "Two Players", "Training", $"Background sound: {Background.Name}", $"CPU difficulty: {Difficulty[cpu.Level]}",
        $"Speech: {Announcer.ShortModeName}", $"Effects volume: {effectsPercent}%", $"Bone crunch on hits: {(Sfx.BoneCrunch ? "On" : "Off")}", "Sound test", "Controls", "Credits", "Quit",
    };
    static bool IsSetting(int i) => i == ItemBackground || i == ItemDifficulty || i == ItemSpeech || i == ItemVolume || i == ItemCrunch;

    static readonly string[] MatchPauseItems = { "Resume", "Restart match", "Controls", "Quit to main menu" };
    string[] TrainingPauseItems => new[]
    {
        "Resume", $"Dummy: {DummyNames[(int)dummy]}", $"Health refill: {(sim.TrainingRefill ? "On" : "Off")}", $"Floor: {FloorName}",
        "Reset positions", "Controls", "Quit to main menu",
    };
    // Training floor test: null = the normal courtyard layout, otherwise the whole stage is one surface.
    Surface? trainingFloor;
    string FloorName => trainingFloor.HasValue ? Capitalize(Stage.Name(trainingFloor.Value)) : "Courtyard, all surfaces";
    static bool IsTrainingSetting(int i) => i >= 1 && i <= 3;
    string[] PauseItems => training ? TrainingPauseItems : MatchPauseItems;
    static readonly string[] MatchItems = { "Rematch", "Main menu" };

    // Each line is both shown on screen and read aloud, one at a time.
    static readonly string[] ControlLines =
    {
        "Player 1 movement: A and D to walk, W to jump, S to crouch.",
        "Player 1 attacks, laid out like controller buttons: J front punch, I back punch, K front kick, L back kick. Hold Space or O to block.",
        "Player 2 movement: arrow keys. Up to jump, down to crouch.",
        "Player 2 attacks: number pad 4 front punch, 8 back punch, 2 front kick, 6 back kick, hold 0 to block. Without a number pad: Delete, Home, End and Page Down, with right Shift or right Control to block. NVDA may use the number pad when Num Lock is off.",
        "Versus CPU and training: you can use either set of keys, or any controller.",
        "Controller, Mortal Kombat layout: left stick or d-pad to move, up to jump, down to crouch. X front punch, Y back punch, A front kick, B back kick. Hold the right trigger to block.",
        "Attack heights: every attack is high, mid, low or overhead, and each sounds different as it swings. High is a crisp, high whoosh. Mid is a middle whoosh. Low is a low whoosh with a foot scraping the floor. Overhead is a deep whoosh after a push off the floor.",
        "Blocking: hold block to block standing. Hold block and down to block crouching. Walking backward does not block, and you cannot block in the air.",
        "Block rules: standing block stops high, mid and overhead attacks, but not lows. Crouching block stops high, mid and low attacks, but not overheads. High attacks also miss you completely while you crouch.",
        "Standing moves: front punch, high. Back punch, high and heavy. Front kick, mid. Back kick, a high roundhouse. Hold toward your opponent and press back punch for an overhead hammer fist.",
        "Crouching moves, hold down: front punch is a crouching jab, mid. Back punch is an uppercut, mid, that launches and knocks down, and beats jump-ins. Front kick is a low kick. Back kick is a sweep, low, that knocks down.",
        "Jump attack: press any attack in the air. Jump attacks are overheads, so they must be blocked standing.",
        "Knockdowns: after a sweep or uppercut the fighter falls, then gets up. They can't be hit while down.",
        "Combos: light attacks, which are front punch, crouching jab and low kick, chain into heavier ones. Front kick into the heavy attacks. Back punch into back kick, uppercut or sweep.",
        "Floors, left to right: grass at the far left, then a dirt path, a gravel path, a shallow stream, the stone court in the middle where both fighters start, an iron drain grate, a wooden deck, and raked sand at the far right. Footsteps, jumps, landings and falls all sound like the surface under each fighter.",
        "Floor test: in training, the training menu has a Floor option that turns the whole stage into one surface, including snow, mud and tile, so you can hear each one on its own.",
        "Listening: footsteps, swings and hits come from where each fighter stands. Kaito's footsteps are slightly lower pitched than Vex's. Torches crackle on the left and right.",
        "Controller menus: d-pad or stick to move, A to select, B to go back, Start to pause. The View button reads the fight status in a match, and the controls elsewhere.",
        "Two players: controller 1 is Kaito, controller 2 is Vex. With one controller, the second player uses the keyboard.",
        "Training: Escape or Start opens the training menu. The dummy can stand, crouch, block standing or crouching, block correctly, jump, attack at one height, attack with mixed heights, or fight back. Use the attack modes to practise blocking by ear. If you block at the wrong height you're told which block you needed. R or the left bumper resets positions. After every hit or combo you hear the damage.",
        "Background sound: the main menu lets you pick from 16 recorded backgrounds, such as thunderstorm, forest, beach, arena crowd, cave and snowy mountain. They're ready for future stages. Sound test on the main menu plays every background, attack, block and footstep on its own.",
        "During a fight, F2, Tab or the View button reads health, time, distance, side, and the floor under each fighter.",
        "Anywhere: F1 reads all controls, Escape pauses or goes back, F11 switches full screen.",
        "Back",
    };

    public void Run(string[] args)
    {
        if (args.Contains("--smoke-test"))
        {
            smokeTestFrames = 640;
            AudioEngine.MasterVolume = 0f;   // silent self-test
            Announcer.Enabled = false;
        }
        int logArg = Array.IndexOf(args, "--speech-log");
        if (logArg >= 0 && logArg + 1 < args.Length)
        {
            Announcer.LogPath = args[logArg + 1];
            AudioEngine.MasterVolume = 0f;   // silent test
            Announcer.Enabled = false;
        }

        SetConfigFlags(ConfigFlags.Msaa4xHint | ConfigFlags.VSyncHint | ConfigFlags.ResizableWindow);
        SetTraceLogLevel(TraceLogLevel.Warning);
        InitWindow(1600, 900, "Iron Court - Alpha 0.9");
        int mon = GetCurrentMonitor();
        int sw = GetMonitorWidth(mon), shh = GetMonitorHeight(mon);
        if (sw > 0 && shh > 0)
        {
            int w = (int)(sw * 0.85f), h = (int)(w * 9f / 16f);
            if (h > shh * 0.85f) { h = (int)(shh * 0.85f); w = (int)(h * 16f / 9f); }
            SetWindowSize(w, h);
            SetWindowPosition((sw - w) / 2, (shh - h) / 2);
        }
        SetExitKey(KeyboardKey.Null);
        SetTargetFPS(0);

        var startClock = System.Diagnostics.Stopwatch.StartNew();
        InitAudioDevice();
        Sfx.Build();
        AudioEngine.Start();
        Announcer.Init();
        var viewClock = System.Diagnostics.Stopwatch.StartNew();
        view.Load();
        viewLoadMs = viewClock.Elapsed.TotalMilliseconds;
        PlayBackground(Background);
        startupMs = startClock.Elapsed.TotalMilliseconds;

        demo.NewMatch();
        // Give NVDA a moment to finish announcing the window before we talk.
        SayLater($"Iron Court, main menu. {ItemText(MenuItems, menuIndex)}. Up and down to choose, Enter or A to select. F1 or the View button for controls.", 0.9f);

        while (!WindowShouldClose())
        {
            float dt = MathF.Min(GetFrameTime(), 0.1f);
            if (IsKeyPressed(KeyboardKey.F11) || (IsKeyDown(KeyboardKey.LeftAlt) && IsKeyPressed(KeyboardKey.Enter)))
            {
                ToggleBorderlessWindowed();
                Announcer.Say(IsWindowState(ConfigFlags.BorderlessWindowMode) ? "Full screen" : "Windowed");
            }
            UpdatePadNav(dt);
            CheckControllers();
            if (IsKeyPressed(KeyboardKey.F1)) Announcer.Say(AllControls());
            // View button (or Tab, F2): status in a match, controls everywhere else
            if (mode != Mode.Fight && mode != Mode.Paused && InfoKey()) Announcer.Say(AllControls());

            if (pendingSpeech != null && (pendingSpeechTimer -= dt) <= 0) { Announcer.Say(pendingSpeech, false); pendingSpeech = null; }

            bool quit = false;
            switch (mode)
            {
                case Mode.Title: quit = UpdateTitle(dt); break;
                case Mode.Controls: UpdateControls(dt); break;
                case Mode.Fight: UpdateFight(dt); break;
                case Mode.Paused: UpdatePause(); break;
                case Mode.SoundTest: UpdateSoundTest(dt); break;
            }
            if (quit) break;
            RunScheduled(dt);

            AmbientExtras(dt);

            BeginDrawing();
            ClearBackground(Color.Black);
            bool inMatch = mode == Mode.Fight || mode == Mode.Paused || (mode == Mode.Controls && controlsReturn == Mode.Paused);
            if (mode == Mode.SoundTest) inMatch = false;
            if (!inMatch)
            {
                view.Update(demo.S, dt, true);
                view.Draw(demo.S, looks, true);
                DrawTitleOverlay();
            }
            else
            {
                view.SetTraining(training, training ? $"Dummy: {DummyNames[(int)dummy]}    Refill: {(sim.TrainingRefill ? "On" : "Off")}    R / LB reset    Esc / Start menu" : null);
                view.Update(sim.S, mode == Mode.Fight ? dt : 0, false);
                view.Draw(sim.S, looks, false);
                view.DrawHud(sim.S, looks, vsCpu && !training);
                if (mode == Mode.Fight && matchMenuShown) DrawMatchMenu();
                if (mode == Mode.Paused) DrawPause();
                if (mode == Mode.Controls) DrawControls(true);
            }

            if (smokeTestFrames > 0)
            {
                smokeTestFrames--;
                Rlgl.DrawRenderBatchActive();
                if (smokeTestFrames == 560 && !args.Contains("--no-shots")) TakeScreenshot("smoke-title.png");
                if (smokeTestFrames == 520) StartMatch(true);
                if ((smokeTestFrames == 300 || smokeTestFrames == 200 || smokeTestFrames == 90) && !args.Contains("--no-shots")) TakeScreenshot($"smoke-fight-{smokeTestFrames}.png");
            }
            EndDrawing();
            if (smokeTestFrames == 0)
            {
                File.WriteAllText("smoke-audio.txt",
                    $"framesMixed={AudioEngine.FramesMixed} voices={AudioEngine.ActiveVoices} peak={AudioEngine.PeakLevel:0.000} soundFilesLoaded={Sfx.LoadedFiles} decodeMs={Sfx.DecodeMs:0} soundBankMs={Sfx.LoadMs:0} graphicsLoadMs={viewLoadMs:0} startupMs={startupMs:0} avgFps={640.0 / Math.Max(0.001, GetTime() - startupMs / 1000.0):0.0} monitorHz={GetMonitorRefreshRate(GetCurrentMonitor())} window={GetRenderWidth()}x{GetRenderHeight()}\n" +
                    $"steps: {string.Join(", ", Enumerable.Range(0, Stage.SurfaceCount).Select(i => $"{(Surface)i}={Sfx.Step[i].Length}/{Sfx.LandOn[i].Length}/{Sfx.FallOn[i].Length}"))}\n" +
                    $"recorded: night={Sfx.NightBed?.Length / Synth.Rate}s wind={Sfx.Wind.Length / Synth.Rate}s fire={Sfx.FireA.Length / Synth.Rate}s owls={Sfx.Owls.Length} gong={Sfx.BellRound.Length / Synth.Rate}s menuMove={Sfx.MenuMove.Length * 1000 / Synth.Rate}ms crouch={Sfx.CrouchRustle.Length}\n" +
                    $"hits fp={Sfx.Hit[1].Length} bp={Sfx.Hit[2].Length} fk={Sfx.Hit[3].Length} bk={Sfx.Hit[4].Length} blocks={Sfx.BlockBy[1].Length}/{Sfx.BlockBy[2].Length} whoosh={Sfx.WhooshLight.Length} falls={Sfx.FallOn[2].Length}\n" +
                    $"nvdaLoaded={Nvda.Loaded} nvdaRunning={Nvda.IsRunning()} nvdaError={Nvda.LoadError} speechMode={Announcer.Mode}" +
                    (args.Contains("--nvda-test") ? $" nvdaSpeakResult={Nvda.TestSpeak("Iron Court NVDA test")}" : ""));
                break;
            }
        }

        Announcer.Shutdown();
        AudioEngine.Stop();
        CloseAudioDevice();
        CloseWindow();
    }

    static string AllControls() => string.Join(" ", ControlLines.Take(ControlLines.Length - 1));

    void SayLater(string text, float seconds) { pendingSpeech = text; pendingSpeechTimer = seconds; }

    // ------------------------------------------------------------------ background sound (stage ambience)
    int backgroundIndex;                       // the chosen background (main menu setting)
    StageSound playingBackground;
    readonly List<int> backgroundVoices = new();
    float thunderPending = -1;                 // lightning first, thunder a moment later
    float[] pendingThunder;

    StageSound Background => Backgrounds.All[backgroundIndex];

    /// Cross-fade to a stage background. The courtyard keeps its own layered recordings
    /// (night bed, wind, crickets, torches); every other background is a stereo bed plus one-offs.
    void PlayBackground(StageSound bg)
    {
        if (playingBackground == bg) return;
        foreach (var id in backgroundVoices) AudioEngine.FadeVoice(id, 0f, 1.5f);
        backgroundVoices.Clear();
        if (playingBackground != null && playingBackground != bg && playingBackground.Key != "courtyard")
        {
            var old = playingBackground;
            Task.Delay(2000).ContinueWith(_ => { if (playingBackground != old) Backgrounds.Unload(old); });
        }
        playingBackground = bg;
        Backgrounds.Load(bg);
        view.Weather = bg.Weather;
        bellTimer = 4 + (float)rng.NextDouble() * 6;
        if (bg.Key == "courtyard")
        {
            // real night countryside recording, two offset copies spread left and right for width
            if (Sfx.NightBed != null)
            {
                backgroundVoices.Add(AudioEngine.Play(Sfx.NightBed, 0.32f, 1f, loop: true, fixedPan: -0.55f, send: 0f, fadeIn: 3f, ambience: true));
                int half = Sfx.NightBed.Length / 2;
                var other = new float[Sfx.NightBed.Length];
                for (int i = 0; i < other.Length; i++) other[i] = Sfx.NightBed[(i + half) % other.Length];
                backgroundVoices.Add(AudioEngine.Play(other, 0.32f, 1f, loop: true, fixedPan: 0.55f, send: 0f, fadeIn: 3f, ambience: true));
            }
            backgroundVoices.Add(AudioEngine.Play(Sfx.Wind, 0.22f, 1f, loop: true, fixedPan: -0.75f, send: 0f, fadeIn: 3f, ambience: true));
            backgroundVoices.Add(AudioEngine.Play(Sfx.WindB, 0.22f, 1f, loop: true, fixedPan: 0.75f, send: 0f, fadeIn: 3f, ambience: true));
            backgroundVoices.Add(AudioEngine.Play(Sfx.Crickets, 0.16f, 1f, spatial: true, x: -12f, z: -9f, loop: true, send: 0.1f, fadeIn: 3f, ambience: true));
            backgroundVoices.Add(AudioEngine.Play(Sfx.CricketsB, 0.14f, 1f, spatial: true, x: 13f, z: -10f, loop: true, send: 0.1f, fadeIn: 3f, ambience: true));
        }
        else if (bg.L != null)
        {
            backgroundVoices.Add(AudioEngine.PlayStereo(bg.L, bg.R, bg.BedGain, loop: true, fadeIn: 2.5f));
        }
        // the two torches burn on every background (they're part of the courtyard set)
        var b = Renderer.BrazierPos;
        backgroundVoices.Add(AudioEngine.Play(Sfx.FireA, 0.75f, 1f, spatial: true, x: b[0].X, z: b[0].Z, loop: true, send: 0.1f, fadeIn: 2f, ambience: true));
        backgroundVoices.Add(AudioEngine.Play(Sfx.FireB, 0.75f, 1f, spatial: true, x: b[1].X, z: b[1].Z, loop: true, send: 0.1f, fadeIn: 2f, ambience: true));
    }

    void AmbientExtras(float dt)
    {
        var bg = playingBackground;
        if (bg == null) return;
        if (thunderPending >= 0 && (thunderPending -= dt) < 0)
        {
            float x = (rng.NextDouble() < 0.5 ? -1 : 1) * (20 + (float)rng.NextDouble() * 40);
            AudioEngine.Play(pendingThunder, bg.ShotGain, Sfx.Vary(0.05f), spatial: true, x: x, z: -50f, send: 0.5f, ambience: true);
        }
        bellTimer -= dt;
        if (bellTimer > 0) return;
        bellTimer = bg.ShotMin + (float)rng.NextDouble() * (bg.ShotMax - bg.ShotMin);
        float side = rng.NextDouble() < 0.5 ? -1 : 1;
        if (bg.Key == "courtyard")
        {
            float x = side * (10 + (float)rng.NextDouble() * 20);
            // now and then a distant temple bell, otherwise an owl in the trees
            if (rng.NextDouble() < 0.35 || Sfx.Owls.Length == 0)
                AudioEngine.Play(Sfx.BellDistant, 1.6f, 0.9f, spatial: true, x: x, z: -40f, send: 0.6f, ambience: true);
            else
                AudioEngine.Play(Sfx.Pick(Sfx.Owls), 0.9f, 1f, spatial: true, x: x * 0.6f, z: -18f, send: 0.3f, ambience: true);
            return;
        }
        if (bg.Shots.Length == 0) return;
        var shot = Sfx.Pick(bg.Shots);
        if (bg.Key == "storm")
        {
            // you see the lightning before you hear the thunder
            view.Lightning();
            pendingThunder = shot;
            thunderPending = 0.25f + (float)rng.NextDouble() * 1.2f;
            return;
        }
        if (bg.Key == "arena") return;   // the arena crowd reacts to the fight instead (see KO)
        float dist = bg.ShotNear + (float)rng.NextDouble() * (bg.ShotFar - bg.ShotNear);
        float sx = side * dist * (0.4f + 0.6f * (float)rng.NextDouble());
        AudioEngine.Play(shot, bg.ShotGain, Sfx.Vary(0.04f), spatial: true, x: sx, z: -dist * 0.8f, send: 0.4f, ambience: true);
    }

    /// The arena crowd cheers and blows horns at a knockout.
    void CrowdReact()
    {
        var bg = playingBackground;
        if (bg == null || bg.Key != "arena" || bg.Shots.Length == 0) return;
        foreach (var (shot, delay) in bg.Shots.Select((s, i) => (s, i * 0.35f)))
        {
            float x = (rng.NextDouble() < 0.5 ? -1 : 1) * (6 + (float)rng.NextDouble() * 8);
            var d = shot;
            Task.Delay((int)(delay * 1000)).ContinueWith(_ => AudioEngine.Play(d, bg.ShotGain, 1f, spatial: true, x: x, z: -8f, send: 0.4f, ambience: true));
        }
    }

    static float M(int simUnits) => simUnits / 1000f;
    static float VoicePitch(int who) => who == 0 ? 0.95f : 1.05f;   // tell the two fighters apart by ear
    // per surface, in Surface enum order: Grass, Dirt, Gravel, Water, Stone, Metal, Wood, Sand, Snow, Mud, Tile
    static readonly float[] StepReverb = { 0.04f, 0.05f, 0.08f, 0.1f, 0.14f, 0.18f, 0.12f, 0.03f, 0.03f, 0.05f, 0.16f };
    static readonly float[] StepGain = { 0.65f, 0.7f, 0.75f, 0.8f, 0.7f, 0.8f, 0.75f, 0.7f, 0.7f, 0.8f, 0.7f };
    static Vector3 Ground(int x) => new(x / 1000f, 0, 0);

    static bool IsHeavy(int attack) => attack > 0 && attack < Sim.Attacks.Length && Sim.Attacks[attack].Heavy;
    static Height HeightOf(int attack) => Sim.Attacks[attack].Height;

    void HandleEvents(Sim s, bool audible)
    {
        foreach (var e in s.Events)
        {
            var who = e.Player;
            switch (e.Type)
            {
                case EvType.RoundIntro:
                {
                    bool final = s.S.P0.Wins == Sim.WinsNeeded - 1 && s.S.P1.Wins == Sim.WinsNeeded - 1;
                    string txt = final ? "FINAL ROUND" : $"ROUND {e.Value}";
                    if (audible)
                    {
                        view.ResetHud();
                        view.Announce(txt, 1.2f, new Color(255, 235, 200, 255));
                        AudioEngine.Play(final ? Sfx.BellFinal : Sfx.BellRound, 0.75f, 1f, send: 0.35f);
                        Announcer.Say(final ? "Final round" : $"Round {e.Value}");
                    }
                    break;
                }
                case EvType.FightStart:
                    if (audible)
                    {
                        view.Announce("FIGHT!", 0.8f, new Color(255, 120, 70, 255));
                        Announcer.Say("Fight!");
                    }
                    break;
                case EvType.Footstep:
                    if (audible) AudioEngine.Play(Sfx.Pick(Sfx.Step[e.Value]), StepGain[e.Value], VoicePitch(who) * Sfx.Vary(0.04f), spatial: true, x: M(e.X), send: StepReverb[e.Value]);
                    view.OnFootfall(Ground(e.X), 0.3f, (Surface)e.Value);
                    break;
                case EvType.Crouch:
                    if (audible) AudioEngine.Play(Sfx.Pick(Sfx.CrouchRustle), 0.5f, VoicePitch(who), spatial: true, x: M(e.X), send: 0.05f);
                    break;
                case EvType.Jump:
                    if (audible)
                    {
                        AudioEngine.Play(Sfx.Pick(Sfx.Step[e.Value]), StepGain[e.Value] * 1.1f, VoicePitch(who) * 0.92f, spatial: true, x: M(e.X), send: StepReverb[e.Value]);
                        AudioEngine.Play(Sfx.Pick(Sfx.WhooshLight), 0.25f, 0.7f, spatial: true, x: M(e.X), send: 0.1f);
                    }
                    view.OnFootfall(Ground(e.X), 0.6f, (Surface)e.Value);
                    break;
                case EvType.Land:
                    if (audible) AudioEngine.Play(Sfx.Pick(Sfx.LandOn[e.Value]), 0.8f, VoicePitch(who) * Sfx.Vary(0.05f), spatial: true, x: M(e.X), send: StepReverb[e.Value] + 0.05f);
                    view.OnFootfall(Ground(e.X), 1f, (Surface)e.Value);
                    break;
                case EvType.Startup:
                {
                    // the wind-up: lows scrape the floor; overheads push off the floor
                    if (!audible) break;
                    var h = HeightOf(e.Value);
                    float x = M(e.X);
                    if (h == Height.Low)
                        AudioEngine.Play(Sfx.Pick(Sfx.Step[e.Value2]), StepGain[e.Value2] * 0.9f, 0.82f * VoicePitch(who), spatial: true, x: x, send: StepReverb[e.Value2]);
                    if (h == Height.Overhead && e.Value == (int)AttackId.Overhead)
                        AudioEngine.Play(Sfx.Pick(Sfx.Step[e.Value2]), StepGain[e.Value2], 0.9f * VoicePitch(who), spatial: true, x: x, send: StepReverb[e.Value2]);   // push off the floor
                    break;
                }
                case EvType.Swing:
                    // the swing itself is voiced by height: high = crisp, mid = middle, low = low, overhead = deep
                    if (audible) AudioEngine.Play(Sfx.Pick(Sfx.SwingBy[e.Value]), 0.55f, Sfx.Vary(0.05f), spatial: true, x: M(e.X), send: 0.12f);
                    if (audible && e.Value == (int)AttackId.Sweep)
                        AudioEngine.Play(Sfx.Pick(Sfx.Step[e.Value2]), StepGain[e.Value2], 0.75f, spatial: true, x: M(e.X), send: StepReverb[e.Value2]);   // the sweep drags along the floor
                    break;
                case EvType.WrongGuard:
                    // blocked at the wrong height: tell the player which block they needed (training)
                    if (audible && training && who == 0)
                        Announcer.Say(HeightOf(e.Value) == Height.Low ? "Low! Block crouching." : HeightOf(e.Value) == Height.Overhead ? "Overhead! Block standing." : "Hit through block.");
                    break;
                case EvType.GetUp:
                    if (audible)
                    {
                        AudioEngine.Play(Sfx.Pick(Sfx.CrouchRustle), 0.6f, VoicePitch(who), spatial: true, x: M(e.X), send: 0.05f);
                        AudioEngine.Play(Sfx.Pick(Sfx.Step[e.Value]), StepGain[e.Value], VoicePitch(who), spatial: true, x: M(e.X), send: StepReverb[e.Value]);
                    }
                    break;
                case EvType.Hit:
                {
                    bool heavy = IsHeavy(e.Value);
                    lastHitAttack = (AttackId)e.Value;
                    if (audible) AudioEngine.Play(Sfx.Pick(Sfx.Hit[e.Value]), heavy ? 1.0f : 0.85f, Sfx.Vary(0.04f), spatial: true, x: M(e.X), send: heavy ? 0.35f : 0.25f);
                    int facing = who == 0 ? s.S.P0.Facing : s.S.P1.Facing;
                    view.OnHit(new Vector3(M(e.X), M(e.Y), 0.15f), heavy, false, 1 - who, facing);
                    view.ShowCombo(who, who == 0 ? s.S.P0.Combo : s.S.P1.Combo);
                    break;
                }
                case EvType.Block:
                {
                    bool heavy = IsHeavy(e.Value);
                    bool low = e.Value2 == 1;   // crouching block
                    if (audible) AudioEngine.Play(Sfx.Pick(low ? Sfx.CrouchBlockBy[e.Value] : Sfx.BlockBy[e.Value]), heavy ? 0.9f : 0.75f, Sfx.Vary(0.05f), spatial: true, x: M(e.X), send: 0.3f);
                    int facing = who == 0 ? s.S.P0.Facing : s.S.P1.Facing;
                    view.OnHit(new Vector3(M(e.X), M(e.Y), 0.15f), heavy, true, 1 - who, facing);
                    if (audible && training)
                        Announcer.Say(who == 0 ? $"{AttackName(e.Value)} blocked" : $"You blocked {Sim.HeightName(HeightOf(e.Value))}, {(low ? "crouching" : "standing")}");
                    break;
                }
                case EvType.ComboEnd:
                    if (audible && training && who == 0)
                        Announcer.Say(e.Value2 > 1 ? $"{e.Value2} hit combo, {e.Value} damage" : $"{AttackName((int)lastHitAttack)}, {e.Value} damage");
                    break;
                case EvType.Refill:
                    if (audible) AudioEngine.Play(Sfx.Refill, 0.6f, who == 0 ? 1f : 1.12f, send: 0.15f);
                    break;
                case EvType.KO:
                    view.OnKO();
                    if (audible)
                    {
                        AudioEngine.Play(Sfx.Ko, 1.0f, 1f, send: 0.35f);
                        CrowdReact();
                        view.Announce("K.O.", 2.2f, new Color(255, 70, 60, 255));
                        Announcer.Say("K.O.!");
                    }
                    break;
                case EvType.BodyFall:
                    if (audible) AudioEngine.Play(Sfx.Pick(Sfx.FallOn[e.Value]), 1.0f, 1f, spatial: true, x: M(e.X), send: 0.35f);
                    view.OnFootfall(Ground(e.X), 2.2f, (Surface)e.Value);
                    break;
                case EvType.TimeUp:
                    if (audible) { view.Announce("TIME", 2f, new Color(255, 220, 120, 255)); Announcer.Say("Time!"); }
                    break;
                case EvType.RoundWin:
                    if (audible && (who == 0 ? s.S.P0.Wins : s.S.P1.Wins) < Sim.WinsNeeded)
                        Announcer.Say($"{Spoken(who)} wins the round. Rounds: Kaito {s.S.P0.Wins}, Vex {s.S.P1.Wins}.", false);
                    break;
                case EvType.MatchWin:
                    if (audible)
                    {
                        promptTimer = 0;
                        matchMenuShown = false;
                        AudioEngine.Play(Sfx.MatchGong, 0.7f, 1f, send: 0.35f);
                        matchIndex = 0;
                        view.Announce($"{looks[who].Name} WINS", 99f, new Color(255, 215, 90, 255), vsCpu ? (who == 0 ? "You win!" : "CPU wins") : $"Player {who + 1} wins");
                        Announcer.Say($"{Spoken(who)} wins the match!", false);
                    }
                    break;
                case EvType.LowHealth:
                    if (audible) Announcer.Say($"{Spoken(who)}, low health.", false);
                    break;
            }
        }
    }

    static string AttackName(int attack) => attack > 0 && attack < Sim.Attacks.Length ? Capitalize(Sim.Attacks[attack].Name) : "Hit";
    static string Capitalize(string s) => string.IsNullOrEmpty(s) ? s : char.ToUpperInvariant(s[0]) + s[1..];
    static string Spoken(int who) => who == 0 ? "Kaito" : "Vex";

    // ------------------------------------------------------------------ input
    static bool Down(params KeyboardKey[] keys) { foreach (var k in keys) if (IsKeyDown(k)) return true; return false; }
    static bool Pressed(params KeyboardKey[] keys) { foreach (var k in keys) if (IsKeyPressed(k)) return true; return false; }
    static bool PressedOrRepeat(params KeyboardKey[] keys) { foreach (var k in keys) if (IsKeyPressed(k) || IsKeyPressedRepeat(k)) return true; return false; }

    // Keyboard layouts. Attack keys form a diamond like a controller's face buttons:
    //   P1: J front punch (left), I back punch (top), K front kick (bottom), L back kick (right)
    //   P2: numpad 4 / 8 / 2 / 6, or Delete / Home / End / Page Down
    static Btn Keyboard(int set, bool fresh)
    {
        Btn b = Btn.None;
        bool A(params KeyboardKey[] k) => Down(k) || fresh && Pressed(k);
        if (set == 0)
        {
            if (Down(KeyboardKey.A)) b |= Btn.Left;
            if (Down(KeyboardKey.D)) b |= Btn.Right;
            if (Down(KeyboardKey.W)) b |= Btn.Up;
            if (Down(KeyboardKey.S)) b |= Btn.Down;
            if (A(KeyboardKey.J)) b |= Btn.FrontPunch;
            if (A(KeyboardKey.I)) b |= Btn.BackPunch;
            if (A(KeyboardKey.K)) b |= Btn.FrontKick;
            if (A(KeyboardKey.L)) b |= Btn.BackKick;
            if (Down(KeyboardKey.Space, KeyboardKey.O)) b |= Btn.Block;
        }
        else
        {
            if (Down(KeyboardKey.Left)) b |= Btn.Left;
            if (Down(KeyboardKey.Right)) b |= Btn.Right;
            if (Down(KeyboardKey.Up)) b |= Btn.Up;
            if (Down(KeyboardKey.Down)) b |= Btn.Down;
            if (A(KeyboardKey.Kp4, KeyboardKey.Delete)) b |= Btn.FrontPunch;
            if (A(KeyboardKey.Kp8, KeyboardKey.Home)) b |= Btn.BackPunch;
            if (A(KeyboardKey.Kp2, KeyboardKey.End)) b |= Btn.FrontKick;
            if (A(KeyboardKey.Kp6, KeyboardKey.PageDown)) b |= Btn.BackKick;
            if (Down(KeyboardKey.Kp0, KeyboardKey.RightShift, KeyboardKey.RightControl)) b |= Btn.Block;
        }
        return b;
    }

    // Controller, Mortal Kombat layout (Xbox names; PlayStation: Square = X, Triangle = Y, Cross = A, Circle = B):
    //   move: left stick or d-pad, up jumps, down crouches
    //   X front punch, Y back punch, A front kick, B back kick, hold right trigger to block
    static Btn Pad(int pad, bool fresh)
    {
        if (!IsGamepadAvailable(pad)) return Btn.None;
        Btn b = Btn.None;
        float ax = GetGamepadAxisMovement(pad, GamepadAxis.LeftX), ay = GetGamepadAxisMovement(pad, GamepadAxis.LeftY);
        bool Held(GamepadButton x) => IsGamepadButtonDown(pad, x);
        bool D(GamepadButton x) => IsGamepadButtonDown(pad, x) || fresh && IsGamepadButtonPressed(pad, x);
        if (Held(GamepadButton.LeftFaceLeft) || ax < -0.45f) b |= Btn.Left;
        if (Held(GamepadButton.LeftFaceRight) || ax > 0.45f) b |= Btn.Right;
        // stick needs a firm push up / down so walking doesn't cause accidental jumps or crouches
        if (Held(GamepadButton.LeftFaceUp) || ay < -0.72f) b |= Btn.Up;
        if (Held(GamepadButton.LeftFaceDown) || ay > 0.72f) b |= Btn.Down;
        if (D(GamepadButton.RightFaceLeft)) b |= Btn.FrontPunch;
        if (D(GamepadButton.RightFaceUp)) b |= Btn.BackPunch;
        if (D(GamepadButton.RightFaceDown)) b |= Btn.FrontKick;
        if (D(GamepadButton.RightFaceRight)) b |= Btn.BackKick;
        if (Held(GamepadButton.RightTrigger2) || GetGamepadAxisMovement(pad, GamepadAxis.RightTrigger) > 0.2f) b |= Btn.Block;
        return b;
    }

    static Btn AnyPad(bool fresh)
    {
        Btn b = Btn.None;
        for (int i = 0; i < 4; i++) b |= Pad(i, fresh);
        return b;
    }

    // ---- controller menu navigation: d-pad or left stick, hold to repeat ----
    static bool padUp, padDown, padLeft, padRight;
    static readonly float[] holdTime = new float[4];
    static readonly float[] nextRepeat = { 0.45f, 0.45f, 0.45f, 0.45f };

    static void UpdatePadNav(float dt)
    {
        var held = new bool[4];
        for (int i = 0; i < 4; i++)
        {
            if (!IsGamepadAvailable(i)) continue;
            float ax = GetGamepadAxisMovement(i, GamepadAxis.LeftX), ay = GetGamepadAxisMovement(i, GamepadAxis.LeftY);
            held[0] |= IsGamepadButtonDown(i, GamepadButton.LeftFaceUp) || ay < -0.6f;
            held[1] |= IsGamepadButtonDown(i, GamepadButton.LeftFaceDown) || ay > 0.6f;
            held[2] |= IsGamepadButtonDown(i, GamepadButton.LeftFaceLeft) || ax < -0.6f;
            held[3] |= IsGamepadButtonDown(i, GamepadButton.LeftFaceRight) || ax > 0.6f;
        }
        var fire = new bool[4];
        for (int d = 0; d < 4; d++)
        {
            if (!held[d]) { holdTime[d] = 0; nextRepeat[d] = 0.45f; continue; }
            if (holdTime[d] == 0) fire[d] = true;
            holdTime[d] += dt;
            if (holdTime[d] >= nextRepeat[d]) { fire[d] = true; nextRepeat[d] += 0.13f; }
        }
        padUp = fire[0] && !held[1]; padDown = fire[1] && !held[0];
        padLeft = fire[2] && !held[3]; padRight = fire[3] && !held[2];
    }

    static bool MenuUp() => PressedOrRepeat(KeyboardKey.Up, KeyboardKey.W) || padUp;
    static bool MenuDown() => PressedOrRepeat(KeyboardKey.Down, KeyboardKey.S) || padDown;
    static bool MenuLeft() => Pressed(KeyboardKey.Left, KeyboardKey.A) || padLeft;
    static bool MenuRight() => Pressed(KeyboardKey.Right, KeyboardKey.D) || padRight;
    static bool MenuOk() => Pressed(KeyboardKey.Enter, KeyboardKey.KpEnter, KeyboardKey.Space) || AnyPadPressed(GamepadButton.RightFaceDown);
    static bool MenuBack() => Pressed(KeyboardKey.Escape, KeyboardKey.Backspace) || AnyPadPressed(GamepadButton.RightFaceRight);
    static bool PauseKey() => Pressed(KeyboardKey.Escape, KeyboardKey.P) || AnyPadPressed(GamepadButton.MiddleRight);
    static bool InfoKey() => Pressed(KeyboardKey.F2, KeyboardKey.Tab) || AnyPadPressed(GamepadButton.MiddleLeft);
    static bool AnyPadPressed(GamepadButton b)
    {
        for (int i = 0; i < 4; i++) if (IsGamepadAvailable(i) && IsGamepadButtonPressed(i, b)) return true;
        return false;
    }

    // Speak when controllers are plugged in or removed.
    readonly bool[] padWasConnected = new bool[4];
    bool padsChecked;
    void CheckControllers()
    {
        for (int i = 0; i < 4; i++)
        {
            bool now = IsGamepadAvailable(i);
            if (now != padWasConnected[i] && padsChecked)
            {
                string name = now ? PadName(i) : "";
                Announcer.Say(now ? $"Controller {i + 1} connected{(name.Length > 0 ? ", " + name : "")}." : $"Controller {i + 1} disconnected.", false);
                if (!now && mode == Mode.Fight && sim.S.Phase == Phase.Fight) OpenPause();
            }
            padWasConnected[i] = now;
        }
        padsChecked = true;
    }

    static string PadName(int i)
    {
        try { return Raylib.GetGamepadName_(i) ?? ""; } catch { return ""; }
    }

    static int PadCount()
    {
        int n = 0;
        for (int i = 0; i < 4; i++) if (IsGamepadAvailable(i)) n++;
        return n;
    }

    // ------------------------------------------------------------------ menu helpers
    static string ItemText(string[] items, int i) => $"{items[i]}, {i + 1} of {items.Length}";

    void MenuSound(bool select) => AudioEngine.Play(select ? Sfx.MenuSelect : Sfx.MenuMove, 0.8f, 1f, send: 0.05f);

    /// Up/down (with key repeat), Home and End. Wraps around. Returns true when the selection moved.
    bool Navigate(ref int index, int count)
    {
        int old = index;
        if (MenuUp()) index = (index + count - 1) % count;
        if (MenuDown()) index = (index + 1) % count;
        if (Pressed(KeyboardKey.Home, KeyboardKey.PageUp)) index = 0;
        if (Pressed(KeyboardKey.End, KeyboardKey.PageDown)) index = count - 1;
        if (index == old) return false;
        MenuSound(false);
        return true;
    }

    // ------------------------------------------------------------------ title
    bool UpdateTitle(float dt)
    {
        RunDemo(dt);

        var items = MenuItems;
        if (Navigate(ref menuIndex, items.Length))
            Announcer.Say(ItemText(MenuItems, menuIndex) + (IsSetting(menuIndex) ? ". Left and right to change." : ""));
        if (IsSetting(menuIndex))
        {
            int dir = MenuRight() ? 1 : MenuLeft() ? -1 : 0;
            if (dir != 0) ChangeSetting(menuIndex, dir);
        }
        if (MenuBack())
        {
            if (menuIndex == ItemQuit) return true;
            menuIndex = ItemQuit; MenuSound(false);
            Announcer.Say($"{ItemText(MenuItems, menuIndex)}. Press select, or back again, to quit.");
        }
        if (MenuOk())
        {
            MenuSound(true);
            switch (menuIndex)
            {
                case ItemVsCpu: StartMatch(true); break;
                case ItemTwoPlayers: StartMatch(false); break;
                case ItemTraining: StartTraining(); break;
                case ItemDifficulty: ChangeSetting(ItemDifficulty, 1); break;
                case ItemVolume: ChangeSetting(ItemVolume, 1); break;
                case ItemSpeech: ChangeSetting(ItemSpeech, 1); break;
                case ItemControls: OpenControls(Mode.Title); break;
                case ItemSoundTest: OpenSoundTest(); break;
                case ItemCrunch: ChangeSetting(ItemCrunch, 1); break;
                case ItemBackground: ChangeSetting(ItemBackground, 1); break;
                case ItemCredits: Announcer.Say(Sfx.Credits); break;
                case ItemQuit: Announcer.Say("Goodbye"); return true;
            }
        }
        return false;
    }

    void ChangeSetting(int item, int dir)
    {
        if (item == ItemCrunch)
        {
            Sfx.SetBoneCrunch(!Sfx.BoneCrunch);
            AudioEngine.Play(Sfx.Pick(Sfx.Hit[(int)AttackId.BackPunch]), 1f, 1f, send: 0.3f);
            Announcer.Say($"Bone crunch on hits: {(Sfx.BoneCrunch ? "On, a dull bone crack under the heavier hits" : "Off, clean impacts")}");
            return;
        }
        if (item == ItemBackground)
        {
            int n = Backgrounds.All.Length;
            backgroundIndex = (backgroundIndex + dir + n) % n;
            MenuSound(false);
            PlayBackground(Background);
            Announcer.Say($"Background sound: {Background.Name}. {Background.Description}");
            return;
        }
        if (item == ItemVolume)
        {
            effectsPercent = Math.Clamp(effectsPercent + dir * 20, 40, 300);
            AudioEngine.EffectsVolume = effectsPercent / 100f;
            // preview: a heavy hit at the new level, from the centre
            AudioEngine.Play(Sfx.Pick(Sfx.Hit[(int)AttackId.BackPunch]), 1f, 1f, send: 0.3f);
            Announcer.Say($"Effects volume {effectsPercent} percent");
            return;
        }
        MenuSound(false);
        if (item == ItemDifficulty)
        {
            cpu.Level = (cpu.Level + dir + 3) % 3;
            Announcer.Say($"CPU difficulty: {Difficulty[cpu.Level]}");
        }
        else
        {
            var next = (SpeechMode)(((int)Announcer.Mode + dir + 3) % 3);
            if (next == SpeechMode.Off)
            {
                Announcer.Say("Speech off. Menu sounds still play. Press left or right on this item to turn speech back on.");
                Announcer.Mode = SpeechMode.Off;
            }
            else
            {
                Announcer.Silence();
                Announcer.Mode = next;
                Announcer.Say($"Speech: {Announcer.ModeName}");
            }
        }
    }

    void RunDemo(float dt)
    {
        // attract-mode demo fight in the background (silent)
        acc += dt;
        while (acc >= 1.0 / Sim.FPS)
        {
            acc -= 1.0 / Sim.FPS;
            demo.Step(demoA.Think(demo.S, 0), demoB.Think(demo.S, 1));
            HandleEvents(demo, false);
            if (demo.S.Phase == Phase.MatchOver && demo.S.PhaseFrame > 180) { demo.NewMatch(); demoA.Reset(); demoB.Reset(); }
        }
    }

    // ------------------------------------------------------------------ controls screen
    void OpenControls(Mode returnTo)
    {
        controlsReturn = returnTo;
        controlsIndex = 0;
        mode = Mode.Controls;
        Announcer.Say($"Controls, {ControlLines.Length} lines. Up and down to read, Escape or B to go back. {ItemText(ControlLines, 0)}");
    }

    void UpdateControls(float dt)
    {
        if (controlsReturn == Mode.Title) RunDemo(dt);
        if (Navigate(ref controlsIndex, ControlLines.Length)) Announcer.Say(ItemText(ControlLines, controlsIndex));
        bool back = MenuBack() || (MenuOk() && controlsIndex == ControlLines.Length - 1);
        if (!back && MenuOk()) Announcer.Say(ControlLines[controlsIndex]);   // Enter repeats the line
        if (back)
        {
            MenuSound(true);
            mode = controlsReturn;
            if (mode == Mode.Title) Announcer.Say($"Main menu. {ItemText(MenuItems, menuIndex)}");
            else Announcer.Say($"{(training ? "Training menu" : "Paused")}. {ItemText(PauseItems, pauseIndex)}");
        }
    }

    // ------------------------------------------------------------------ fight
    void StartMatch(bool cpuP2)
    {
        training = false;
        Stage.Override = null;
        vsCpu = cpuP2;
        sim.NewMatch();
        cpu.Reset();
        acc = 0;
        promptTimer = 0;
        matchMenuShown = false;
        mode = Mode.Fight;
        view.ResetHud();
        view.Announce("", 0, Color.White);
        int pads = PadCount();
        string who;
        if (cpuP2) who = $"Versus CPU, {Difficulty[cpu.Level]}. You are Kaito, starting on the left.";
        else if (pads >= 2) who = "Two players. Controller 1 is Kaito on the left, controller 2 is Vex on the right.";
        else if (pads == 1) who = "Two players. Controller 1 or the W A S D keys is Kaito on the left. Vex on the right uses the arrow keys and number pad. Plug in a second controller for Vex.";
        else who = "Two players. W A S D keys are Kaito on the left, arrow keys are Vex on the right.";
        Announcer.Say(who);
    }

    void StartTraining()
    {
        training = true;
        Stage.Override = trainingFloor;
        vsCpu = true;
        sim.NewTraining();
        cpu.Reset();
        acc = 0;
        dummyTimer = 0;
        matchMenuShown = false;
        mode = Mode.Fight;
        view.ResetHud();
        view.Announce("TRAINING", 1.2f, new Color(120, 220, 255, 255));
        Announcer.Say($"Training. You are Kaito on {Stage.Name(Stage.SurfaceAt(-1800))}, the dummy Vex is to your right. Dummy: {DummyNames[(int)dummy]}. Floor: {FloorName}. " +
                      "Escape or Start for the training menu. R or left bumper resets positions. F2 for status.");
    }

    Btn DummyInput()
    {
        dummyTimer++;
        var me = sim.S.P1;
        var you = sim.S.P0;
        switch (dummy)
        {
            case Dummy.Crouch: return Btn.Down;
            case Dummy.Block: return Btn.Block;
            case Dummy.CrouchBlock: return Btn.Block | Btn.Down;
            case Dummy.SmartBlock:
            {
                // blocks everything at the right height: crouches for lows, stands for everything else
                bool low = you.State == FState.Attack && you.Attack != AttackId.None && Sim.Attacks[(int)you.Attack].Height == Height.Low;
                return Btn.Block | (low ? Btn.Down : Btn.None);
            }
            case Dummy.Jump: return dummyTimer % 75 < 3 ? Btn.Up : Btn.None;
            case Dummy.FightBack: return cpu.Think(sim.S, 1);
            case Dummy.AttackHigh:
            case Dummy.AttackMid:
            case Dummy.AttackLow:
            case Dummy.AttackOverhead:
            case Dummy.AttackMixed:
            {
                // walk into range, then attack at the chosen height every 1.6 seconds
                Btn fwd = you.X > me.X ? Btn.Right : Btn.Left;
                int dist = Math.Abs(you.X - me.X);
                if (dist > 1050) return fwd;
                if (dummyTimer % 96 != 0) return Btn.None;
                var h = dummy switch
                {
                    Dummy.AttackHigh => Height.High,
                    Dummy.AttackMid => Height.Mid,
                    Dummy.AttackLow => Height.Low,
                    Dummy.AttackOverhead => Height.Overhead,
                    _ => (Height)rng.Next(4),
                };
                bool alt = rng.NextDouble() < 0.5;
                return h switch
                {
                    Height.High => alt ? Btn.FrontPunch : Btn.BackPunch,
                    Height.Mid => alt ? Btn.FrontKick : Btn.Down | Btn.FrontPunch,
                    Height.Low => alt ? Btn.Down | Btn.FrontKick : Btn.Down | Btn.BackKick,
                    _ => fwd | Btn.BackPunch,
                };
            }
            default: return Btn.None;
        }
    }

    void OpenPause()
    {
        mode = Mode.Paused; pauseIndex = 0; MenuSound(true);
        Announcer.Say($"{(training ? "Training menu" : "Paused")}. {ItemText(PauseItems, 0)}");
    }

    void UpdateFight(float dt)
    {
        if (sim.S.Phase == Phase.MatchOver) { UpdateMatchOver(dt); }
        else if (PauseKey()) { OpenPause(); return; }
        if (InfoKey()) SpeakStatus();
        if (training && (Pressed(KeyboardKey.R) || AnyPadPressed(GamepadButton.LeftTrigger1))) ResetTrainingPositions();

        acc += dt;
        bool fresh = true;
        while (acc >= 1.0 / Sim.FPS)
        {
            acc -= 1.0 / Sim.FPS;
            Btn p0, p1;
            if (training)
            {
                p0 = Keyboard(0, fresh) | Keyboard(1, fresh) | AnyPad(fresh);
                p1 = DummyInput();
            }
            else if (vsCpu)
            {
                // versus CPU: every keyboard set and every controller drives Kaito
                p0 = smokeTestFrames > 0 ? smokeCpu.Think(sim.S, 0) : Keyboard(0, fresh) | Keyboard(1, fresh) | AnyPad(fresh);
                p1 = cpu.Think(sim.S, 1);
            }
            else
            {
                p0 = Keyboard(0, fresh) | Pad(0, fresh);
                p1 = Keyboard(1, fresh) | Pad(1, fresh);
            }
            fresh = false;
            sim.Step(p0, p1);
            HandleEvents(sim, true);
        }
    }

    void ResetTrainingPositions()
    {
        sim.ResetPositions();
        cpu.Reset();
        view.ResetHud();
        MenuSound(true);
        Announcer.Say("Positions reset");
    }

    void UpdateMatchOver(float dt)
    {
        promptTimer += dt;
        if (promptTimer < 2.2f) return;
        if (!matchMenuShown)
        {
            matchMenuShown = true;
            matchIndex = 0;
            Announcer.Say(ItemText(MatchItems, 0), false);
            return;
        }
        if (Navigate(ref matchIndex, MatchItems.Length)) Announcer.Say(ItemText(MatchItems, matchIndex));
        if (MenuBack()) { MenuSound(true); ToTitle(); return; }
        if (MenuOk())
        {
            MenuSound(true);
            if (matchIndex == 0) StartMatch(vsCpu); else ToTitle();
        }
    }

    void SpeakStatus()
    {
        var s = sim.S;
        int h0 = s.P0.Health * 100 / Sim.MaxHealth, h1 = s.P1.Health * 100 / Sim.MaxHealth;
        float dist = MathF.Abs(s.P1.X - s.P0.X) / 1000f;
        string side = s.P1.X > s.P0.X ? "right" : "left";
        string range = dist < 1.0f ? "very close" : dist < 1.6f ? "close" : dist < 3f ? "mid range" : "far";
        string floors = $"Kaito on {Stage.Name(Stage.SurfaceAt(s.P0.X))}, Vex on {Stage.Name(Stage.SurfaceAt(s.P1.X))}.";
        float wall0 = Sim.StageHalf - Math.Abs(s.P0.X);
        string wall = wall0 < 800 ? $" Kaito is near the {(s.P0.X < 0 ? "left" : "right")} edge." : "";
        string head = training
            ? $"Training. Dummy: {DummyNames[(int)dummy]}. Kaito {h0} percent, Vex {h1} percent."
            : $"Kaito {h0} percent. Vex {h1} percent. Time {(s.Timer + Sim.FPS - 1) / Sim.FPS}.";
        string tail = training ? "" : $" Rounds: Kaito {s.P0.Wins}, Vex {s.P1.Wins}.";
        Announcer.Say($"{head} Vex is {range}, {dist:0.0} meters to Kaito's {side}. {floors}{wall}{tail}");
    }

    void UpdatePause()
    {
        var items = PauseItems;
        if (InfoKey()) SpeakStatus();
        if (Navigate(ref pauseIndex, items.Length)) Announcer.Say(ItemText(PauseItems, pauseIndex) + (training && IsTrainingSetting(pauseIndex) ? ". Left and right to change." : ""));
        if (PauseKey() || AnyPadPressed(GamepadButton.RightFaceRight) || Pressed(KeyboardKey.Backspace)) { Resume(); return; }

        if (training && IsTrainingSetting(pauseIndex))
        {
            int dir = MenuRight() ? 1 : MenuLeft() ? -1 : 0;
            if (dir == 0 && MenuOk()) dir = 1;
            if (dir != 0) { ChangeTrainingSetting(pauseIndex, dir); return; }
        }
        if (!MenuOk()) return;
        MenuSound(true);
        if (training)
        {
            switch (pauseIndex)
            {
                case 0: Resume(); break;
                case 4: ResetTrainingPositions(); mode = Mode.Fight; acc = 0; break;
                case 5: OpenControls(Mode.Paused); break;
                case 6: ToTitle(); break;
            }
        }
        else
        {
            switch (pauseIndex)
            {
                case 0: Resume(); break;
                case 1: StartMatch(vsCpu); break;
                case 2: OpenControls(Mode.Paused); break;
                case 3: ToTitle(); break;
            }
        }
    }

    void ChangeTrainingSetting(int item, int dir)
    {
        MenuSound(false);
        if (item == 1)
        {
            int n = DummyNames.Length;
            dummy = (Dummy)(((int)dummy + dir + n) % n);
            dummyTimer = 0;
            cpu.Reset();
            Announcer.Say($"Dummy: {DummyNames[(int)dummy]}");
        }
        else if (item == 3)
        {
            // cycle: courtyard (all surfaces), then each single surface
            int cur = trainingFloor.HasValue ? (int)trainingFloor.Value + 1 : 0, n = Stage.SurfaceCount + 1;
            int next = (cur + dir + n) % n;
            trainingFloor = next == 0 ? null : (Surface)(next - 1);
            Stage.Override = trainingFloor;
            Announcer.Say($"Floor: {FloorName}");
            // let you hear it straight away: one step on the new floor under Kaito
            var s = Stage.SurfaceAt(sim.S.P0.X);
            AudioEngine.Play(Sfx.Pick(Sfx.Step[(int)s]), StepGain[(int)s], 0.95f, send: StepReverb[(int)s]);
        }
        else
        {
            sim.TrainingRefill = !sim.TrainingRefill;
            Announcer.Say($"Health refill: {(sim.TrainingRefill ? "On" : "Off")}");
        }
    }

    void Resume() { mode = Mode.Fight; acc = 0; MenuSound(true); Announcer.Say("Resumed"); }

    void ToTitle()
    {
        mode = Mode.Title;
        training = false;
        Stage.Override = null;
        menuIndex = 0;
        acc = 0;
        matchMenuShown = false;
        view.Announce("", 0, Color.White);
        Announcer.Say($"Main menu. {ItemText(MenuItems, menuIndex)}");
    }

    // ------------------------------------------------------------------ sound test
    // A browsable list of every sound in the game, grouped by category, read by the screen reader.
    sealed record TestItem(string Category, string Name, Action Play);
    List<TestItem> testItems;
    int testIndex;
    readonly List<(float At, Action Do)> scheduled = new();
    float scheduleClock;

    void Later(float seconds, Action a) => scheduled.Add((scheduleClock + seconds, a));

    void RunScheduled(float dt)
    {
        scheduleClock += dt;
        for (int i = scheduled.Count - 1; i >= 0; i--)
            if (scheduled[i].At <= scheduleClock) { var a = scheduled[i].Do; scheduled.RemoveAt(i); a(); }
    }

    List<TestItem> BuildSoundTest()
    {
        var list = new List<TestItem>();
        foreach (var bg in Backgrounds.All)
        {
            var b = bg;
            list.Add(new("Backgrounds", $"{b.Name}. {b.Description}", () =>
            {
                PlayBackground(b);
                if (b.Shots.Length > 0) { bellTimer = 1.5f; }   // play a one-off sound soon so you hear it
                if (b.Key == "arena") Later(2.5f, CrowdReact);
            }));
        }
        for (int a = 1; a < Sim.Attacks.Length; a++)
        {
            int id = a;
            var d = Sim.Attacks[a];
            list.Add(new("Attacks", $"{Capitalize(d.Name)}, {Sim.HeightName(d.Height)}: wind-up and swing, hit, standing block, crouching block", () =>
            {
                int stone = (int)Surface.Stone;
                if (d.Height == Height.Low) AudioEngine.Play(Sfx.Pick(Sfx.Step[stone]), StepGain[stone] * 0.9f, 0.82f, send: StepReverb[stone]);
                Later(0.15f, () => AudioEngine.Play(Sfx.Pick(Sfx.SwingBy[id]), 0.55f, 1f, send: 0.12f));
                Later(0.55f, () => AudioEngine.Play(Sfx.Pick(Sfx.Hit[id]), d.Heavy ? 1f : 0.85f, 1f, send: 0.3f));
                Later(1.35f, () => AudioEngine.Play(Sfx.Pick(Sfx.BlockBy[id]), 0.85f, 1f, send: 0.3f));
                Later(2.05f, () => AudioEngine.Play(Sfx.Pick(Sfx.CrouchBlockBy[id]), 0.85f, 1f, send: 0.3f));
            }));
        }
        for (int s = 0; s < Stage.SurfaceCount; s++)
        {
            int surf = s;
            list.Add(new("Footsteps", $"{Capitalize(Stage.Name((Surface)s))}: six steps walking left to right, a jump landing, then a body fall", () =>
            {
                for (int k = 0; k < 6; k++)
                {
                    float x = -2.5f + k;
                    Later(k * 0.42f, () => AudioEngine.Play(Sfx.Pick(Sfx.Step[surf]), StepGain[surf], 0.95f * Sfx.Vary(0.04f), spatial: true, x: x, send: StepReverb[surf]));
                }
                Later(2.9f, () => AudioEngine.Play(Sfx.Pick(Sfx.LandOn[surf]), 0.8f, 1f, spatial: true, x: 2.5f, send: StepReverb[surf] + 0.05f));
                Later(3.9f, () => AudioEngine.Play(Sfx.Pick(Sfx.FallOn[surf]), 1f, 1f, spatial: true, x: 2.5f, send: 0.35f));
            }));
        }
        list.Add(new("Fight sounds", "Knockout", () => AudioEngine.Play(Sfx.Ko, 1f, 1f, send: 0.35f)));
        list.Add(new("Fight sounds", "Round start gong", () => AudioEngine.Play(Sfx.BellRound, 0.75f, 1f, send: 0.35f)));
        list.Add(new("Fight sounds", "Final round gong", () => AudioEngine.Play(Sfx.BellFinal, 0.75f, 1f, send: 0.35f)));
        list.Add(new("Fight sounds", "Match won gong", () => AudioEngine.Play(Sfx.MatchGong, 0.7f, 1f, send: 0.35f)));
        list.Add(new("Fight sounds", "Crouch, cloth movement", () => AudioEngine.Play(Sfx.Pick(Sfx.CrouchRustle), 0.6f, 1f, send: 0.05f)));
        list.Add(new("Fight sounds", "Training health refill", () => AudioEngine.Play(Sfx.Refill, 0.6f, 1f, send: 0.15f)));
        list.Add(new("Menu sounds", "Menu move", () => AudioEngine.Play(Sfx.MenuMove, 0.8f, 1f, send: 0.05f)));
        list.Add(new("Menu sounds", "Menu select", () => AudioEngine.Play(Sfx.MenuSelect, 0.8f, 1f, send: 0.05f)));
        return list;
    }

    void OpenSoundTest()
    {
        testItems ??= BuildSoundTest();
        mode = Mode.SoundTest;
        testIndex = 0;
        Announcer.Say($"Sound test, {testItems.Count} sounds in {testItems.Select(t => t.Category).Distinct().Count()} groups. " +
                      $"Up and down to choose, left and right to jump between groups, Enter to play, Escape to go back. {TestText(0)}");
    }

    string TestText(int i)
    {
        var t = testItems[i];
        bool firstInGroup = i == 0 || testItems[i - 1].Category != t.Category;
        return $"{(firstInGroup ? t.Category + ". " : "")}{t.Name}, {i + 1} of {testItems.Count}";
    }

    void UpdateSoundTest(float dt)
    {
        RunDemo(dt);
        if (Navigate(ref testIndex, testItems.Count)) Announcer.Say(TestText(testIndex));
        int jump = MenuRight() ? 1 : MenuLeft() ? -1 : 0;
        if (jump != 0)
        {
            // jump to the first item of the next / previous group
            string cat = testItems[testIndex].Category;
            int i = testIndex;
            if (jump > 0) { while (i < testItems.Count && testItems[i].Category == cat) i++; if (i >= testItems.Count) i = 0; }
            else
            {
                while (i > 0 && testItems[i - 1].Category == cat) i--;            // start of this group
                i = i == 0 ? testItems.Count - 1 : i - 1;                         // last item of previous group
                string prev = testItems[i].Category;
                while (i > 0 && testItems[i - 1].Category == prev) i--;           // its start
            }
            testIndex = i;
            MenuSound(false);
            Announcer.Say(TestText(testIndex));
        }
        if (MenuOk()) { scheduled.Clear(); testItems[testIndex].Play(); }
        if (MenuBack())
        {
            scheduled.Clear();
            MenuSound(true);
            PlayBackground(Background);   // back to the chosen background
            mode = Mode.Title;
            Announcer.Say($"Main menu. {ItemText(MenuItems, menuIndex)}");
        }
    }

    void DrawSoundTest()
    {
        int w = GetScreenWidth(), h = GetScreenHeight();
        float u = view.UiScale;
        float x = 110 * u, top = 360 * u, line = 46 * u;
        view.Text($"SOUND TEST  -  {testItems[testIndex].Category}", x, 320 * u - 46 * u, 34, new Color(120, 220, 255, 255));
        int visible = Math.Max(3, (int)((h - top - 80 * u) / line));
        int start = Math.Clamp(testIndex - visible / 2, 0, Math.Max(0, testItems.Count - visible));
        int maxChars = (int)(w * 0.85f / (12.5f * u));
        for (int k = 0; k < visible && start + k < testItems.Count; k++)
        {
            int i = start + k;
            bool sel = i == testIndex;
            float y = top + k * line;
            if (sel) DrawRectangleGradientH((int)(x - 20 * u), (int)(y - 4 * u), (int)(w * 0.85f), (int)(line - 4 * u), new Color(200, 50, 40, 190), new Color(200, 50, 40, 0));
            string t = $"{testItems[i].Category}: {testItems[i].Name}";
            if (t.Length > maxChars) t = t.Substring(0, Math.Max(10, maxChars - 3)) + "...";
            view.Text(t, x, y, 24, sel ? Color.White : new Color(215, 215, 225, 220));
        }
        view.Text("Up / Down choose    Left / Right change group    Enter play    Esc back", x, h - 60 * u, 24, new Color(220, 220, 230, 180));
    }

    // ------------------------------------------------------------------ drawing
    void DrawTitleOverlay()
    {
        int w = GetScreenWidth(), h = GetScreenHeight();
        float u = view.UiScale;
        DrawRectangleGradientH(0, 0, (int)(w * 0.6f), h, new Color(0, 0, 0, 200), new Color(0, 0, 0, 0));
        float x = 110 * u;
        view.Text("IRON COURT", x, 130 * u, 150, new Color(255, 236, 210, 255));
        view.Text("ALPHA 0.9", x + 6 * u, 280 * u, 34, new Color(255, 120, 80, 255));

        if (mode == Mode.Controls) { DrawControls(false); return; }
        if (mode == Mode.SoundTest) { DrawSoundTest(); return; }

        var items = MenuItems;
        for (int i = 0; i < items.Length; i++)
        {
            bool sel = i == menuIndex;
            float y = 335 * u + i * 54 * u;
            if (sel) DrawRectangleGradientH((int)(x - 30 * u), (int)(y - 5 * u), (int)(640 * u), (int)(50 * u), new Color(200, 50, 40, 200), new Color(200, 50, 40, 0));
            string label = IsSetting(i) ? $"<  {items[i]}  >" : items[i];
            view.Text(label, x, y, 40, sel ? Color.White : new Color(200, 200, 210, 220));
        }
        if (menuIndex == ItemCredits)
        {
            string[] credits =
            {
                "Hit impacts: Henri K. W. Rapp - Free Kick & Punch Impact Sound Effects Library (CC BY 3.0)",
                "Footsteps: heyheythere - Footsteps SFX Free (CC BY 4.0)",
                "Footsteps, punches, body falls, whooshes: BigSoundBank.com - Joseph Sardin and contributors (CC0)",
                "Screen reader speech: NVDA controller client by NV Access",
            };
            for (int i = 0; i < credits.Length; i++) view.Text(credits[i], x, h - 230 * u + i * 32 * u, 22, new Color(230, 230, 240, 220));
        }
        view.Text("Arrows / D-pad / stick to choose    Enter / A to select    Esc / B back    F1 / View: controls", x, h - 80 * u, 26, new Color(220, 220, 230, 180));
    }

    void DrawControls(bool overlay)
    {
        int w = GetScreenWidth(), h = GetScreenHeight();
        float u = view.UiScale;
        if (overlay) DrawRectangle(0, 0, w, h, new Color(0, 0, 0, 200));
        float x = 110 * u, top = overlay ? 130 * u : 360 * u, line = 52 * u;
        if (overlay) view.Text("CONTROLS", x, 40 * u, 64, Color.White);
        int visible = Math.Max(3, (int)((h - top - 60 * u) / line));
        int start = Math.Clamp(controlsIndex - visible / 2, 0, Math.Max(0, ControlLines.Length - visible));
        int maxChars = (int)(w * 0.85f / (13.5f * u));
        for (int k = 0; k < visible && start + k < ControlLines.Length; k++)
        {
            int i = start + k;
            bool sel = i == controlsIndex;
            float y = top + k * line;
            if (sel) DrawRectangleGradientH((int)(x - 20 * u), (int)(y - 4 * u), (int)(w * 0.85f), (int)(line - 4 * u), new Color(200, 50, 40, 190), new Color(200, 50, 40, 0));
            string t = ControlLines[i];
            if (t.Length > maxChars) t = t.Substring(0, Math.Max(10, maxChars - 3)) + "...";
            view.Text(t, x, y, 26, sel ? Color.White : new Color(215, 215, 225, 220));
        }
    }

    void DrawMatchMenu()
    {
        int w = GetScreenWidth(), h = GetScreenHeight();
        float u = view.UiScale;
        for (int i = 0; i < MatchItems.Length; i++)
        {
            bool sel = i == matchIndex;
            float y = h * 0.66f + i * 68 * u;
            if (sel) DrawRectangle((int)(w / 2f - 220 * u), (int)(y - 6 * u), (int)(440 * u), (int)(60 * u), new Color(200, 50, 40, 200));
            view.Text(MatchItems[i], w / 2f, y, 46, sel ? Color.White : new Color(210, 210, 220, 230), 0.5f);
        }
    }

    void DrawPause()
    {
        int w = GetScreenWidth(), h = GetScreenHeight();
        float u = view.UiScale;
        DrawRectangle(0, 0, w, h, new Color(0, 0, 0, 150));
        view.Text(training ? "TRAINING" : "PAUSED", w / 2f, h * 0.18f, 110, Color.White, 0.5f);
        var items = PauseItems;
        for (int i = 0; i < items.Length; i++)
        {
            bool sel = i == pauseIndex;
            float y = h * 0.36f + i * 66 * u;
            if (sel) DrawRectangle((int)(w / 2f - 300 * u), (int)(y - 6 * u), (int)(600 * u), (int)(58 * u), new Color(200, 50, 40, 190));
            string label = training && IsTrainingSetting(i) ? $"<  {items[i]}  >" : items[i];
            view.Text(label, w / 2f, y, 44, sel ? Color.White : new Color(200, 200, 210, 220), 0.5f);
        }
    }
}
