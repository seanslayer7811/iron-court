using System.Collections.Concurrent;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Raylib_cs;

namespace IronCourt;

// Custom stereo mixer with 3D positioning:
//  - equal-power panning from the listener's angle to the source
//  - interaural time delay + head-shadow low-pass on the far ear (works great on headphones)
//  - distance attenuation
//  - a shared reverb (stone courtyard) fed by per-voice sends
// The mixer runs on the audio thread via raylib's stream callback.
public static unsafe class AudioEngine
{
    public const int Rate = Synth.Rate;
    const float ListenerDepth = 4.0f;    // metres in front of the fight plane
    const float RefDist = 4.0f;

    sealed class Voice
    {
        public int Id;
        public float[] Data;
        public double Pos;
        public float Rate = 1f;
        public float Gain = 1f;
        public bool Spatial;
        public float X, Z;
        public float FixedPan;
        public bool Loop;
        public float Send;
        public float LpL, LpR;
        public float FadeGain = 1f, FadeTarget = 1f, FadeStep;
        public bool StopWhenSilent;
        public bool Ambience;   // ambience bus (background) vs effects bus (fight sounds, menus)
        public float[] DataR;   // stereo recordings (ambience beds): right channel; Data is left
    }

    enum CmdType { Play, Stop, Fade }
    struct Cmd { public CmdType Type; public Voice Voice; public int Id; public float Target; public float Seconds; }

    static readonly ConcurrentQueue<Cmd> commands = new();
    static readonly List<Voice> voices = new();
    static AudioStream stream;
    static int nextId = 1;
    static bool started;

    public static volatile float ListenerX;
    public static volatile float MasterVolume = 0.9f;
    public static volatile float EffectsVolume = 1.8f;    // fight sounds: hits, blocks, swings, steps (menu adjustable)
    public static volatile float AmbienceVolume = 0.6f;   // night ambience, wind, fire, owls
    public static float LimiterReduction;                 // test stat: deepest gain reduction (0..1)
    public static volatile float ReverbAmount = 1f;
    public static long FramesMixed;
    public static int ActiveVoices;
    public static float PeakLevel;

    static Reverb reverb;

    public static void Start()
    {
        reverb = new Reverb();
        Raylib.SetAudioStreamBufferSizeDefault(1024);
        stream = Raylib.LoadAudioStream(Rate, 32, 2);
        Raylib.SetAudioStreamCallback(stream, &Callback);
        Raylib.PlayAudioStream(stream);
        started = true;
    }

    public static void Stop()
    {
        if (!started) return;
        Raylib.StopAudioStream(stream);
        Raylib.UnloadAudioStream(stream);
        started = false;
    }

    /// Play a one-shot. x/z in metres (world). spatial=false uses fixedPan (-1..1).
    public static int Play(float[] data, float gain = 1f, float pitch = 1f, bool spatial = false, float x = 0, float z = 0,
                           float send = 0.2f, bool loop = false, float fixedPan = 0f, float fadeIn = 0f, bool ambience = false)
    {
        if (data == null) return 0;
        var v = new Voice
        {
            Id = Interlocked.Increment(ref nextId), Data = data, Rate = pitch, Gain = gain, Spatial = spatial,
            X = x, Z = z, Send = send, Loop = loop, FixedPan = fixedPan, Ambience = ambience,
        };
        if (fadeIn > 0) { v.FadeGain = 0; v.FadeTarget = 1; v.FadeStep = 1f / (fadeIn * Rate); }
        commands.Enqueue(new Cmd { Type = CmdType.Play, Voice = v });
        return v.Id;
    }

    /// Play a stereo recording as-is (no 3D placement): used for background beds.
    public static int PlayStereo(float[] left, float[] right, float gain, bool loop, bool ambience = true, float fadeIn = 0f, float send = 0f)
    {
        if (left == null) return 0;
        var v = new Voice
        {
            Id = Interlocked.Increment(ref nextId), Data = left, DataR = right ?? left, Gain = gain,
            Loop = loop, Ambience = ambience, Send = send,
        };
        if (fadeIn > 0) { v.FadeGain = 0; v.FadeTarget = 1; v.FadeStep = 1f / (fadeIn * Rate); }
        commands.Enqueue(new Cmd { Type = CmdType.Play, Voice = v });
        return v.Id;
    }

    public static void StopVoice(int id) => commands.Enqueue(new Cmd { Type = CmdType.Stop, Id = id });
    public static void FadeVoice(int id, float target, float seconds) => commands.Enqueue(new Cmd { Type = CmdType.Fade, Id = id, Target = target, Seconds = seconds });

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    static void Callback(void* buffer, uint frames)
    {
        float* outp = (float*)buffer;
        try { Mix(outp, (int)frames); }
        catch { for (int i = 0; i < frames * 2; i++) outp[i] = 0; }
    }

    static float[] dry = Array.Empty<float>();
    static float[] wetIn = Array.Empty<float>();

    static void Mix(float* outp, int frames)
    {
        while (commands.TryDequeue(out var c))
        {
            switch (c.Type)
            {
                case CmdType.Play: voices.Add(c.Voice); break;
                case CmdType.Stop: voices.RemoveAll(v => v.Id == c.Id); break;
                case CmdType.Fade:
                    foreach (var v in voices)
                        if (v.Id == c.Id)
                        {
                            v.FadeTarget = c.Target;
                            v.FadeStep = Math.Abs(c.Target - v.FadeGain) / MathF.Max(1, c.Seconds * Rate);
                            v.StopWhenSilent = c.Target <= 0;
                        }
                    break;
            }
        }

        if (dry.Length < frames * 2) { dry = new float[frames * 2]; wetIn = new float[frames]; }
        Array.Clear(dry, 0, frames * 2);
        Array.Clear(wetIn, 0, frames);
        float lx = ListenerX;

        for (int vi = voices.Count - 1; vi >= 0; vi--)
        {
            var v = voices[vi];
            float pan, dist;
            if (v.Spatial)
            {
                float dx = v.X - lx, dz = ListenerDepth - v.Z;
                dist = MathF.Sqrt(dx * dx + dz * dz);
                pan = Math.Clamp(dx / MathF.Max(0.001f, dist), -1f, 1f) * 1.15f;
                pan = Math.Clamp(pan, -1f, 1f);
            }
            else { pan = v.FixedPan; dist = RefDist; }

            float att = RefDist / MathF.Max(RefDist, dist);
            float angle = (pan + 1f) * MathF.PI / 4f;
            float vg = v.Gain * (v.Ambience ? AmbienceVolume : EffectsVolume);
            float gl = MathF.Cos(angle) * vg * att, gr = MathF.Sin(angle) * vg * att;
            // far-ear delay (up to ~0.65 ms) and head shadow filter
            float itd = MathF.Abs(pan) * 0.00065f * Rate * v.Rate;
            // gentle head shadow on the far ear only: keeps direction cues without dulling the sound
            float shadowCut = 20000f - 12000f * MathF.Abs(pan);
            float shadowA = 1f - MathF.Exp(-2f * MathF.PI * shadowCut / Rate);
            bool rightIsFar = pan < 0;
            float send = v.Send;

            float[] data = v.Data;
            int len = data.Length;
            bool finished = false;
            if (v.DataR != null)
            {
                // stereo bed: play both channels straight through
                float[] dr = v.DataR;
                float sg = v.Gain * (v.Ambience ? AmbienceVolume : EffectsVolume) * 0.75f;
                for (int i = 0; i < frames; i++)
                {
                    if (v.FadeGain != v.FadeTarget)
                    {
                        if (v.FadeGain < v.FadeTarget) v.FadeGain = MathF.Min(v.FadeTarget, v.FadeGain + v.FadeStep);
                        else v.FadeGain = MathF.Max(v.FadeTarget, v.FadeGain - v.FadeStep);
                    }
                    float l = Sample(data, v.Pos, v.Loop), r = Sample(dr, v.Pos, v.Loop);
                    dry[i * 2] += l * sg * v.FadeGain;
                    dry[i * 2 + 1] += r * sg * v.FadeGain;
                    if (v.Send > 0) wetIn[i] += (l + r) * 0.5f * sg * v.Send * v.FadeGain;
                    v.Pos += 1;
                    if (v.Pos >= len) { if (v.Loop) v.Pos -= len; else { finished = true; break; } }
                }
                if (finished || (v.StopWhenSilent && v.FadeGain <= 0)) voices.RemoveAt(vi);
                continue;
            }
            for (int i = 0; i < frames; i++)
            {
                if (v.FadeGain != v.FadeTarget)
                {
                    if (v.FadeGain < v.FadeTarget) v.FadeGain = MathF.Min(v.FadeTarget, v.FadeGain + v.FadeStep);
                    else v.FadeGain = MathF.Max(v.FadeTarget, v.FadeGain - v.FadeStep);
                }
                float near = Sample(data, v.Pos, v.Loop);
                float far = Sample(data, v.Pos - itd, v.Loop);
                float fg = v.FadeGain;
                float sl, sr;
                if (rightIsFar) { v.LpR += shadowA * (far - v.LpR); sl = near; sr = v.LpR; }
                else { v.LpL += shadowA * (far - v.LpL); sl = v.LpL; sr = near; }
                dry[i * 2] += sl * gl * fg;
                dry[i * 2 + 1] += sr * gr * fg;
                wetIn[i] += near * vg * MathF.Sqrt(att) * send * fg;

                v.Pos += v.Rate;
                if (v.Pos >= len)
                {
                    if (v.Loop) v.Pos -= len;
                    else if (v.Pos - itd >= len) { finished = true; break; }
                }
            }
            if (finished || (v.StopWhenSilent && v.FadeGain <= 0)) voices.RemoveAt(vi);
        }

        FramesMixed += frames;
        ActiveVoices = voices.Count;
        float peak = 0;
        for (int i = 0; i < frames * 2; i++) peak = MathF.Max(peak, MathF.Abs(dry[i]));
        if (peak > PeakLevel) PeakLevel = peak;
        float master = MasterVolume, revAmt = ReverbAmount;
        for (int i = 0; i < frames; i++)
        {
            reverb.Process(wetIn[i] * revAmt, out float rl, out float rr);
            float l = (dry[i * 2] + rl) * master;
            float r = (dry[i * 2 + 1] + rr) * master;

            // Peak limiter: lets the effects run hot (loud, punchy) without harsh clipping.
            // Very fast attack catches the transient, a slower release keeps the tail full.
            float p = MathF.Max(MathF.Abs(l), MathF.Abs(r));
            float need = p > LimitThreshold ? LimitThreshold / p : 1f;
            if (need < limGain) limGain += (need - limGain) * LimitAttack;
            else limGain += (need - limGain) * LimitRelease;
            if (1f - limGain > LimiterReduction) LimiterReduction = 1f - limGain;
            outp[i * 2] = SoftClip(l * limGain);
            outp[i * 2 + 1] = SoftClip(r * limGain);
        }
    }

    const float LimitThreshold = 0.92f;
    static readonly float LimitAttack = 1f - MathF.Exp(-1f / (0.0002f * Rate));   // ~0.2 ms
    static readonly float LimitRelease = 1f - MathF.Exp(-1f / (0.12f * Rate));    // ~120 ms
    static float limGain = 1f;

    // 4-point Hermite interpolation: much cleaner than linear when sounds are pitch-varied
    // (no dulling or aliasing "grit"), so recordings keep their studio quality.
    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    static float Sample(float[] d, double pos, bool loop)
    {
        int len = d.Length;
        if (pos < 0) { if (!loop) return 0; pos += len; }
        int i1 = (int)pos;
        float t = (float)(pos - i1);
        if (i1 >= len) { if (!loop) return 0; i1 %= len; }
        float xm1 = At(d, i1 - 1, loop), x0 = d[i1], x1 = At(d, i1 + 1, loop), x2 = At(d, i1 + 2, loop);
        float c1 = 0.5f * (x1 - xm1);
        float c2 = xm1 - 2.5f * x0 + 2f * x1 - 0.5f * x2;
        float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * t + c2) * t + c1) * t + x0;
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    static float At(float[] d, int i, bool loop)
    {
        int len = d.Length;
        if (i < 0) return loop ? d[i + len] : 0;
        if (i >= len) return loop ? d[i - len] : 0;
        return d[i];
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)]
    static float SoftClip(float x)
    {
        if (x > 3f) return 1f;
        if (x < -3f) return -1f;
        return x * (27f + x * x) / (27f + 9f * x * x);
    }

    // Freeverb-style stereo reverb.
    sealed class Reverb
    {
        readonly Comb[] cl, cr; readonly AllPass[] al, ar;
        public Reverb()
        {
            // full 8-comb / 4-allpass Freeverb network: dense, smooth tail without metallic ringing
            int[] combs = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
            int[] alls = { 556, 441, 341, 225 };
            float scale = Rate / 44100f;
            cl = combs.Select(c => new Comb((int)(c * scale), 0.84f, 0.42f)).ToArray();
            cr = combs.Select(c => new Comb((int)((c + 23) * scale), 0.84f, 0.42f)).ToArray();
            al = alls.Select(a => new AllPass((int)(a * scale))).ToArray();
            ar = alls.Select(a => new AllPass((int)((a + 23) * scale))).ToArray();
        }
        public void Process(float input, out float l, out float r)
        {
            float x = input * 0.08f; l = 0; r = 0;
            for (int i = 0; i < cl.Length; i++) { l += cl[i].Run(x); r += cr[i].Run(x); }
            for (int i = 0; i < al.Length; i++) { l = al[i].Run(l); r = ar[i].Run(r); }
        }
    }
    sealed class Comb
    {
        readonly float[] buf; int idx; readonly float fb, damp; float store;
        public Comb(int n, float fb, float damp) { buf = new float[n]; this.fb = fb; this.damp = damp; }
        public float Run(float x)
        {
            float y = buf[idx];
            store = y * (1 - damp) + store * damp;
            buf[idx] = x + store * fb;
            if (++idx >= buf.Length) idx = 0;
            return y;
        }
    }
    sealed class AllPass
    {
        readonly float[] buf; int idx;
        public AllPass(int n) { buf = new float[n]; }
        public float Run(float x)
        {
            float b = buf[idx];
            float y = -x + b;
            buf[idx] = x + b * 0.5f;
            if (++idx >= buf.Length) idx = 0;
            return y;
        }
    }
}

// Sound bank. Recorded sounds are built into the exe from the sfx folder:
//   henri_*.wav  Henri K. W. Rapp, "Free Kick & Punch Impact Sound Effects Library"
//                24-bit/48 kHz studio foley, CC BY 3.0  -> all hits
//   hey_*.wav    heyheythere, "Footsteps SFX Free", 24-bit/48 kHz, CC BY 4.0 -> footsteps, jump, landing
//   bsb_*.ogg    BigSoundBank.com (Joseph Sardin and contributors), CC0 -> footstep recordings,
//                punches (used for blocks), body falls, whooshes
// Ambience, bells and UI sounds are generated in code (Synth.cs).
public static unsafe class Sfx
{
    public const string Credits =
        "Sound credits. Hit impacts: Free Kick and Punch Impact Sound Effects Library by Henri K. W. Rapp, henrirapp.com, licensed CC BY 3.0. " +
        "Footsteps: Footsteps SFX Free by heyheythere, heyheythere.itch.io, licensed CC BY 4.0. " +
        "Footsteps on stone, wood, grass, gravel, dirt, water, snow and mud, jump landings, bone crack and crunch foley, whip snaps, splashes, punches, body falls, whooshes, gongs, bells, night ambience, wind, insects, owls and fire recorded by BigSoundBank.com, Joseph Sardin and contributors, public domain CC0. " +
        "Speech: NVDA controller client by NV Access. Everything else made for Iron Court.";

    public static float[][] WhooshLight, WhooshHeavy, CrouchRustle, GiSnap;
    const int AttackCount = 11;
    public static float[][][] Hit = new float[AttackCount][][];          // by AttackId (the active bank)
    static readonly float[][][] HitClean = new float[AttackCount][][];
    static readonly float[][][] HitBone = new float[AttackCount][][];
    public static bool BoneCrunch;   // menu setting, off by default

    public static void SetBoneCrunch(bool on)
    {
        BoneCrunch = on;
        var src = on ? HitBone : HitClean;
        for (int i = 0; i < AttackCount; i++) Hit[i] = src[i];
    }
    public static float[][][] BlockBy = new float[AttackCount][][];      // standing block, by AttackId
    public static float[][][] CrouchBlockBy = new float[AttackCount][][]; // crouching block, by AttackId
    public static float[][][] SwingBy = new float[AttackCount][][];      // the swing, voiced by height
    public static float[][][] Step = new float[Stage.SurfaceCount][][];     // by Surface
    public static float[][][] LandOn = new float[Stage.SurfaceCount][][];   // by Surface
    public static float[][][] FallOn = new float[Stage.SurfaceCount][][];   // by Surface
    public static float[] Ko, BellRound, BellDistant, MenuMove, MenuSelect, Wind, WindB, Crickets, CricketsB, FireA, FireB, Refill;
    public static int LoadedFiles;

    public static void Build()
    {
        var total = System.Diagnostics.Stopwatch.StartNew();
        DecodeAll();
        BuildInner();
        decoded.Clear();   // raw decodes are no longer needed once the bank is built
        LoadMs = total.Elapsed.TotalMilliseconds;
    }

    static void BuildInner()
    {
        // ---- hits: studio body impacts (sorted by weight, analysed offline) layered with real crunch foley ----
        float[][] Henri(params int[] ids) => ids.Select(i => LoadEmbedded($"henri_{i:00}.wav")).Where(d => d != null).Select(d => Normalize(d, 0.95f)).ToArray();
        // celery bone cracks, low-passed so only the dull crack remains (no crispy, tearing top end)
        var bones = new[] { "bsb_0596.ogg", "bsb_1408.ogg", "bsb_1409.ogg" }.Select(LoadEmbedded).Where(d => d != null).Select(d => LowPass(d, 2500f)).ToArray();
        var gore = Enumerable.Range(2593, 4).Select(i => LoadEmbedded($"bsb_{i}.ogg")).Where(d => d != null).ToArray();              // wet crunch
        var snaps = Enumerable.Range(2949, 4).Select(i => LoadEmbedded($"bsb_{i}.ogg")).Where(d => d != null)
                              .Select(d => HighPass(Cut(d, 0.25f), 900f)).ToArray();                                               // whip crack: just the snap
        // body + crunch + snap, then gently driven so the layers glue into one hard hit
        float[][] Crunchy(float[][] body, float crunch, float wet, float snap, float drive) => body.Select((b, i) =>
        {
            var mix = b;
            if (bones.Length > 0 && crunch > 0) mix = MixAt(mix, Cut(bones[i % bones.Length], 0.5f), crunch, 0.004f);
            if (gore.Length > 0 && wet > 0) mix = MixAt(mix, Cut(gore[(i + 1) % gore.Length], 0.6f), wet, 0.006f);
            if (snaps.Length > 0 && snap > 0) mix = MixAt(mix, snaps[i % snaps.Length], snap, 0f);
            return Normalize(Drive(Normalize(mix, 1f), drive), 0.97f);
        }).ToArray();
        var light = Henri(26, 36, 35, 34, 7, 19, 15, 12);
        var medium = Henri(28, 27, 31, 33, 32, 10, 30, 11, 3);
        var heavy = Henri(6, 24, 20, 13, 2, 22, 5, 14, 16);
        var heaviest = Henri(8, 21, 4, 23, 1, 9, 25, 39, 29, 18);
        float[][] P(float[][] set, float pitch) => set.Select(d => Repitch(d, pitch)).ToArray();
        // Two banks: clean studio impacts (default) and the same with a low-passed bone crack under heavy hits.
        // The wet "gore" crunch and the whip snap were removed: they read as fabric ripping.
        void Bank(float[][][] dest, bool bone)
        {
            float B(float amount) => bone ? amount : 0f;
            dest[(int)AttackId.FrontPunch] = Crunchy(light, B(0.1f), 0f, 0f, 1.6f);              // snappy jab to the face
            dest[(int)AttackId.FrontKick] = Crunchy(medium, B(0.25f), 0f, 0f, 1.8f);             // thudding kick to the body
            dest[(int)AttackId.BackPunch] = Crunchy(heavy, B(0.35f), 0f, 0f, 2.1f);              // heavy cross
            dest[(int)AttackId.BackKick] = Crunchy(heaviest, B(0.4f), 0f, 0f, 2.3f);             // roundhouse
            dest[(int)AttackId.AirKick] = Crunchy(P(medium, 0.95f), B(0.25f), 0f, 0f, 1.9f);     // jump-in kick
            dest[(int)AttackId.CrouchPunch] = Crunchy(P(light, 1.06f), B(0.08f), 0f, 0f, 1.5f);  // short body jab
            dest[(int)AttackId.Uppercut] = Crunchy(P(heavy, 0.94f), B(0.45f), 0f, 0f, 2.3f);     // uppercut
            dest[(int)AttackId.LowKick] = Crunchy(P(medium, 1.15f).Select(d => HighPass(d, 140f)).ToArray(), B(0.3f), 0f, 0f, 1.7f); // shin knock
            dest[(int)AttackId.Sweep] = Crunchy(P(medium, 0.9f), B(0.2f), 0f, 0f, 1.9f);         // legs taken out (body fall follows)
            dest[(int)AttackId.Overhead] = Crunchy(P(heaviest, 0.9f), B(0.5f), 0f, 0f, 2.5f);    // hammer fist on the head
        }
        Bank(HitClean, false);
        Bank(HitBone, true);
        SetBoneCrunch(BoneCrunch);
        var koHits = Crunchy(Henri(37, 38), 0f, 0f, 0f, 2.5f);

        // ---- blocks: a muffled, padded version of the impact (no chest thump) with a slap on the guard ----
        var guardSlaps = Enumerable.Range(2459, 10).Select(i => LoadEmbedded($"bsb_{i:0000}.ogg"))
            .Concat(SplitFile("bsb_0806.ogg").Take(3)).Concat(SplitFile("bsb_0597.ogg").Take(3))
            .Where(d => d != null).ToArray();
        float[][] Guard(float[][] src, float pitch, float gain) => src.Select((s, i) =>
            Normalize(MixAt(HighPass(Repitch(s, pitch), 320f), guardSlaps.Length > 0 ? LowPass(HighPass(guardSlaps[i % guardSlaps.Length], 200f), 3500f) : null, 0.45f), gain)).ToArray();
        var lightBlock = Guard(Hit[(int)AttackId.FrontPunch], 1.18f, 0.7f);
        var heavyBlock = Guard(Hit[(int)AttackId.BackPunch], 1.1f, 0.82f);
        var kickBlock = Guard(Hit[(int)AttackId.FrontKick], 1.1f, 0.75f);
        for (int a = 1; a < AttackCount; a++)
        {
            var d = Sim.Attacks[a];
            BlockBy[a] = d.Heavy ? heavyBlock : d.Light ? lightBlock : kickBlock;
            // crouching block: forearms low and close, a duller, lower guard thud
            CrouchBlockBy[a] = BlockBy[a].Select(x => Normalize(Repitch(x, 0.86f), 0.8f)).ToArray();
        }

        // ---- footsteps per surface ----
        // step_<surface>_NN.wav: single steps cut ahead of time from BigSoundBank field recordings (--bake-steps)
        // hey_*.wav: heyheythere studio steps (24-bit). Few takes on some surfaces are stretched with small
        // pitch/tone variations so repeats are not identical.
        IEnumerable<float[]> Hey(params string[] names) => names.Select(n => LoadEmbedded($"hey_{n}.wav")).Where(d => d != null).SelectMany(d => Split(d));
        IEnumerable<float[]> Baked(string group) => Prefixed($"step_{group}_");
        IEnumerable<float[]> Variants(IEnumerable<float[]> src) => src.SelectMany(d => new[] { d, Repitch(d, 0.94f), Repitch(d, 1.06f), HighPass(Repitch(d, 0.97f), 120f) });
        void Set(Surface s, IEnumerable<float[]> src) => Step[(int)s] = Steps(src);

        Set(Surface.Stone, Hey("walk_concrete_02", "run_concrete_02").Concat(Baked("stone")));
        Set(Surface.Wood, Hey("walk_wood_01", "walk_old_wood_01", "sneakers_wood_01").Concat(Baked("wood")));
        Set(Surface.Grass, Hey("walk_grass_01", "walk_leaves_01").Concat(Baked("grass")));
        Set(Surface.Gravel, Hey("walk_gravel_02", "run_gravel_01").Concat(Baked("gravel")));
        Set(Surface.Dirt, Hey("walk_dirt_01").Concat(Baked("dirt")));
        Set(Surface.Water, Hey("walk_puddle_01", "walk_wade_01").Concat(Baked("water")));
        Set(Surface.Metal, Variants(Hey("walk_metal_01", "walk_grate_01").Concat(Baked("metal"))));
        Set(Surface.Sand, Variants(Hey("walk_sand_01")));
        Set(Surface.Snow, Hey("walk_snow_02").Concat(Baked("snow")));
        Set(Surface.Mud, Hey("walk_mud_01").Concat(Baked("mud")));
        Set(Surface.Tile, Variants(Hey("walk_tile_01", "walk_marble_01")));

        var landThud = LoadEmbedded("hey_land_concrete_01.wav");
        var landGrass = Baked("landgrass").ToArray();
        var landWood = Baked("landwood").ToArray();
        var splashSmall = Enumerable.Range(1529, 3).Select(i => LoadEmbedded($"bsb_{i}.ogg")).Where(d => d != null).Select(d => Fade(Cut(d, 1.2f), 0.001f, 0.4f)).ToArray();
        var splashBig = new[] { 1519, 1521 }.Select(i => LoadEmbedded($"bsb_{i}.ogg")).Where(d => d != null).Select(d => Fade(Cut(d, 2.5f), 0.001f, 0.8f)).ToArray();
        var bodyFalls = Enumerable.Range(2452, 5).Select(i => LoadEmbedded($"bsb_{i:0000}.ogg")).Where(d => d != null).ToArray();
        bool Hard(int s) => s == (int)Surface.Stone || s == (int)Surface.Tile || s == (int)Surface.Metal || s == (int)Surface.Wood;

        for (int s = 0; s < Stage.SurfaceCount; s++)
        {
            if (Step[s] == null || Step[s].Length == 0) Step[s] = Step[(int)Surface.Stone] ?? Enumerable.Range(0, 6).Select(i => Synth.Footstep(600 + i)).ToArray();
            var steps = Step[s];
            // landing: real jump-landing recordings where we have them, otherwise both feet on the surface a beat apart
            var lands = new List<float[]>();
            if (s == (int)Surface.Grass) lands.AddRange(landGrass);
            if (s == (int)Surface.Wood) lands.AddRange(landWood);
            for (int i = 0; i < 4; i++)
            {
                var feet = MixAt(Repitch(steps[i % steps.Length], 0.9f), Repitch(steps[(i + 3) % steps.Length], 0.88f), 0.85f, 0.035f);
                if (s == (int)Surface.Water && splashSmall.Length > 0) feet = MixAt(feet, splashSmall[i % splashSmall.Length], 0.8f);
                else if (landThud != null) feet = MixAt(feet, landThud, Hard(s) ? 0.55f : 0.2f);
                lands.Add(feet);
            }
            LandOn[s] = lands.Select(d => Normalize(d, 0.9f)).ToArray();
            // body fall: recorded body fall plus the surface under it (a big splash in water)
            FallOn[s] = Enumerable.Range(0, Math.Max(1, bodyFalls.Length)).Select(i =>
            {
                var body = bodyFalls.Length > 0 ? bodyFalls[i] : Synth.BodyFall(800 + i);
                var texture = s == (int)Surface.Water && splashBig.Length > 0 ? splashBig[i % splashBig.Length] : Repitch(steps[(i * 2) % steps.Length], 0.8f);
                float tg = s == (int)Surface.Water ? 1.1f : Hard(s) ? 0.35f : 0.65f;
                return Normalize(MixAt(body, texture, tg, 0.015f), 0.97f);
            }).ToArray();
        }

        // ---- swings: recorded whooshes (stereo 48 kHz, folded to mono for 3D placement) ----
        var whooshes = Enumerable.Range(1795, 8).Select(i => LoadEmbedded($"bsb_{i}.ogg")).Where(d => d != null).Select(w => Normalize(w, 0.6f)).ToArray();
        if (whooshes.Length == 0) whooshes = Enumerable.Range(0, 4).Select(i => Synth.Whoosh(400 + i, false)).ToArray();
        WhooshLight = whooshes.Select(w => Normalize(Repitch(w, 1.25f), 0.42f)).ToArray();
        WhooshHeavy = whooshes.Select(w => Normalize(Repitch(w, 0.92f), 0.58f)).ToArray();
        // Each height has its own swing so you can hear what's coming:
        //   high = crisp and high, mid = middle, low = low and close to the floor, overhead = deep and long
        float[][] Swing(float pitch, float gain, float cutLow) => whooshes.Select(w => Normalize(HighPass(Repitch(w, pitch), cutLow), gain)).ToArray();
        var swingHigh = Swing(1.45f, 0.45f, 600f);
        var swingHighHeavy = Swing(1.2f, 0.55f, 400f);
        var swingMid = Swing(1.0f, 0.5f, 200f);
        var swingLow = Swing(0.78f, 0.55f, 60f);
        var swingOverhead = Swing(0.62f, 0.65f, 40f);
        for (int a = 1; a < AttackCount; a++)
        {
            var d = Sim.Attacks[a];
            SwingBy[a] = d.Height switch
            {
                Height.High => d.Heavy ? swingHighHeavy : swingHigh,
                Height.Mid => swingMid,
                Height.Low => swingLow,
                _ => swingOverhead,
            };
        }
        // the gi snapping as a big move winds up
        GiSnap = Split(LoadEmbedded("bsb_0013.ogg")).Take(4).Select(d => Normalize(HighPass(Fade(Cut(d, 0.3f), 0.002f, 0.08f), 300f), 0.5f)).ToArray();

        // ---- cloth movement for crouching ----
        CrouchRustle = SplitFile("bsb_0013.ogg").Take(6).Select(d => Normalize(LowPass(Fade(d, 0.004f, 0.08f), 2800f), 0.3f)).ToArray();
        if (CrouchRustle.Length == 0) CrouchRustle = Hey("scuff_concrete_01").Select(d => Normalize(d, 0.3f)).ToArray();

        // ---- gongs and bells (real recordings) ----
        var gongSweet = LoadEmbedded("bsb_1482.ogg");
        var gongStrong = LoadEmbedded("bsb_1483.ogg");
        var gongStrong2 = LoadEmbedded("bsb_1484.ogg");
        var gongHuge = LoadEmbedded("bsb_1485.ogg");
        BellRound = Normalize(Fade(Cut(gongSweet, 7f), 0.002f, 2.0f), 0.8f);
        BellFinal = Normalize(Fade(Cut(gongStrong, 9f), 0.002f, 3.0f), 0.9f);
        MatchGong = Normalize(Fade(Cut(gongStrong2 ?? gongStrong, 10f), 0.002f, 3.5f), 0.9f);
        // knockout: the heaviest studio impact with a huge gong behind it
        Ko = Normalize(MixAt(koHits.Length > 0 ? koHits[0] : null, Fade(Cut(gongHuge, 9f), 0.002f, 3.5f), 0.55f, 0.04f) ?? Synth.KoBoom(), 1f);
        BellDistant = Normalize(Fade(Cut(LoadEmbedded("bsb_0830.ogg"), 12f), 0.01f, 4f), 0.9f);
        Owls = new[] { "bsb_0429.ogg", "bsb_2477.ogg" }.SelectMany(n => SplitFile(n).Take(3)).Select(d => Normalize(Fade(d, 0.01f, 0.1f), 0.8f)).ToArray();

        // ---- interface: a mechanical switch click to move, a small real bell to select ----
        var sw = SplitFile("bsb_0321.ogg").FirstOrDefault();
        MenuMove = sw != null ? Normalize(Fade(Cut(sw, 0.15f), 0.001f, 0.03f), 0.4f) : Synth.Tone(880f, 0.08f, 0.02f);
        var smallBell = LoadEmbedded("bsb_0292.ogg");
        MenuSelect = smallBell != null ? Normalize(Fade(Cut(smallBell, 1.2f), 0.001f, 0.6f), 0.35f) : Synth.Tone(660f, 0.25f, 0.08f);
        Refill = smallBell != null ? Normalize(Repitch(Fade(Cut(smallBell, 1.0f), 0.001f, 0.5f), 1.5f), 0.25f) : Synth.Tone(1320f, 0.35f, 0.12f);

        // ---- ambience: real night countryside, wind in grass, insects, a big wood fire ----
        NightBed = Seamless(Cut(LoadEmbedded("bsb_0110.ogg"), 150f), 3f);
        Wind = Seamless(LoadEmbedded("bsb_0908.ogg"), 3f);
        WindB = Wind != null ? Rotate(Wind, Wind.Length / 2) : null;
        Crickets = Seamless(LoadEmbedded("bsb_0424.ogg"), 2f);
        CricketsB = Seamless(LoadEmbedded("bsb_0426.ogg"), 2f);
        FireA = Seamless(LoadEmbedded("bsb_0988.ogg"), 2f);
        FireB = FireA != null ? Rotate(FireA, FireA.Length / 3) : null;
        // fall back to generated beds only if a recording is missing
        Wind ??= Synth.Wind(11); WindB ??= Synth.Wind(12);
        Crickets ??= Synth.Crickets(21); CricketsB ??= Synth.Crickets(22);
        FireA ??= Synth.Fire(31); FireB ??= Synth.Fire(32);
    }

    public static float[] NightBed, BellFinal, MatchGong;
    public static double DecodeMs, LoadMs;
    public static float[][] Owls = Array.Empty<float[]>();

    /// Soft saturation: thickens transients and adds crunch without hard clipping.
    static float[] Drive(float[] d, float amount)
    {
        if (d == null) return null;
        var o = new float[d.Length];
        float norm = 1f / MathF.Tanh(amount);
        for (int i = 0; i < d.Length; i++) o[i] = MathF.Tanh(d[i] * amount) * norm;
        return o;
    }

    static float[] Cut(float[] d, float seconds)
    {
        if (d == null) return null;
        int n = Math.Min(d.Length, (int)(seconds * Synth.Rate));
        return d[..n];
    }

    static float[] Fade(float[] d, float inSec, float outSec)
    {
        if (d == null) return null;
        var o = (float[])d.Clone();
        int a = Math.Min(o.Length / 2, (int)(inSec * Synth.Rate)), b = Math.Min(o.Length / 2, (int)(outSec * Synth.Rate));
        for (int i = 0; i < a; i++) o[i] *= i / (float)a;
        for (int i = 0; i < b; i++) o[o.Length - 1 - i] *= i / (float)b;
        return o;
    }

    /// Makes a recording loop without a click: the tail is crossfaded into the head.
    static float[] Seamless(float[] d, float xfSeconds)
    {
        if (d == null) return null;
        int xf = Math.Min(d.Length / 3, (int)(xfSeconds * Synth.Rate));
        int n = d.Length - xf;
        var o = new float[n];
        Array.Copy(d, o, n);
        for (int i = 0; i < xf; i++)
        {
            float t = i / (float)xf;
            float a = MathF.Sqrt(t), b = MathF.Sqrt(1 - t);   // equal-power crossfade
            o[i] = d[i] * a + d[n + i] * b;
        }
        return Normalize(o, 0.6f);
    }

    static float[] Rotate(float[] d, int by)
    {
        var o = new float[d.Length];
        for (int i = 0; i < d.Length; i++) o[i] = d[(i + by) % d.Length];
        return o;
    }

    static readonly Random r = new();
    static readonly Dictionary<float[][], int> lastPick = new();
    /// Random pick that never repeats the same variation twice in a row.
    public static float[] Pick(float[][] set)
    {
        if (set == null || set.Length == 0) return null;
        int i = r.Next(set.Length);
        if (set.Length > 1 && lastPick.TryGetValue(set, out int last) && i == last) i = (i + 1 + r.Next(set.Length - 1)) % set.Length;
        lastPick[set] = i;
        return set[i];
    }
    public static float Vary(float amount) => 1f + ((float)r.NextDouble() * 2 - 1) * amount;

    // ---------------------------------------------------------------- loading helpers
    static float[][] Files(string pattern, int from, int to)
    {
        var list = new List<float[]>();
        for (int i = from; i <= to; i++)
        {
            var d = LoadEmbedded(string.Format(pattern, i));
            if (d != null) list.Add(d);
        }
        return list.ToArray();
    }

    static readonly System.Collections.Concurrent.ConcurrentDictionary<string, float[]> decoded = new();

    /// Decode every embedded recording up front, in parallel across CPU cores.
    static void DecodeAll()
    {
        var sw = System.Diagnostics.Stopwatch.StartNew();
        // stage backgrounds (amb_*) are large: they're decoded only when that background is chosen
        var names = typeof(Sfx).Assembly.GetManifestResourceNames().Where(n => n.StartsWith("sfx/") && !n.StartsWith("sfx/amb_")).Select(n => n[4..]).ToArray();
        Parallel.ForEach(names, n => { var d = Decode(n); if (d != null) decoded[n] = d; });
        DecodeMs = sw.Elapsed.TotalMilliseconds;
    }

    static float[] LoadEmbedded(string name) => decoded.TryGetValue(name, out var d) ? d : Decode(name);

    public static float[] LoadMono(string name) => Decode(name);
    public static float[] Prepare(float[] d, float maxSeconds, float fadeOut) => d == null ? null : Normalize(Fade(Cut(d, maxSeconds), 0.005f, fadeOut), 0.9f);

    /// Decode a stereo background bed and make it loop seamlessly. Mono recordings get a
    /// time-offset copy on the right channel so they still sound wide.
    public static (float[] L, float[] R) LoadStereoBed(string name, float maxSeconds)
    {
        try
        {
            using var s = typeof(Sfx).Assembly.GetManifestResourceStream("sfx/" + name);
            if (s == null) return (null, null);
            using var ms = new MemoryStream();
            s.CopyTo(ms);
            var bytes = ms.ToArray();
            Wave w = Raylib.LoadWaveFromMemory(Path.GetExtension(name).ToLowerInvariant(), bytes);
            if (w.SampleCount == 0) return (null, null);
            bool stereo = w.Channels >= 2;
            Raylib.WaveFormat(ref w, Synth.Rate, 32, stereo ? 2 : 1);
            int frames = (int)Math.Min(w.SampleCount, (uint)(maxSeconds * Synth.Rate));
            float* p = Raylib.LoadWaveSamples(w);
            var l = new float[frames]; var r = new float[frames];
            for (int i = 0; i < frames; i++)
            {
                l[i] = stereo ? p[i * 2] : p[i];
                r[i] = stereo ? p[i * 2 + 1] : p[i];
            }
            Raylib.UnloadWaveSamples(p);
            Raylib.UnloadWave(w);
            if (!stereo) r = Rotate(l, l.Length / 2);
            // seamless loop: equal-power crossfade of the tail into the head, both channels
            int xf = Math.Min(frames / 3, 3 * Synth.Rate), n = frames - xf;
            var lo = new float[n]; var ro = new float[n];
            Array.Copy(l, lo, n); Array.Copy(r, ro, n);
            for (int i = 0; i < xf; i++)
            {
                float t = i / (float)xf, a = MathF.Sqrt(t), b = MathF.Sqrt(1 - t);
                lo[i] = l[i] * a + l[n + i] * b;
                ro[i] = r[i] * a + r[n + i] * b;
            }
            float peak = 0;
            for (int i = 0; i < n; i++) peak = MathF.Max(peak, MathF.Max(MathF.Abs(lo[i]), MathF.Abs(ro[i])));
            if (peak > 0) { float g = 0.7f / peak; for (int i = 0; i < n; i++) { lo[i] *= g; ro[i] *= g; } }
            return (lo, ro);
        }
        catch { return (null, null); }
    }

    public static bool HasResource(string name) => typeof(Sfx).Assembly.GetManifestResourceInfo("sfx/" + name) != null;

    static float[] Decode(string name)
    {
        try
        {
            using var s = typeof(Sfx).Assembly.GetManifestResourceStream("sfx/" + name);
            if (s == null) return null;
            using var ms = new MemoryStream();
            s.CopyTo(ms);
            return DecodeBytes(ms.ToArray(), Path.GetExtension(name));
        }
        catch { return null; }
    }

    static float[] DecodeBytes(byte[] bytes, string ext)
    {
        try
        {
            Wave w = Raylib.LoadWaveFromMemory(ext.ToLowerInvariant(), bytes);
            if (w.SampleCount == 0) return null;
            Raylib.WaveFormat(ref w, Synth.Rate, 32, 1);
            float* p = Raylib.LoadWaveSamples(w);
            var data = new float[w.SampleCount];
            for (int i = 0; i < data.Length; i++) data[i] = p[i];
            Raylib.UnloadWaveSamples(p);
            Raylib.UnloadWave(w);
            Interlocked.Increment(ref LoadedFiles);
            return TrimSilence(data);
        }
        catch { return null; }
    }

    static float[] TrimSilence(float[] d)
    {
        float peak = 0; foreach (var v in d) peak = MathF.Max(peak, MathF.Abs(v));
        if (peak <= 0) return d;
        float th = peak * 0.02f;
        int a = 0; while (a < d.Length && MathF.Abs(d[a]) < th) a++;
        int b = d.Length - 1; while (b > a && MathF.Abs(d[b]) < th) b--;
        a = Math.Max(0, a - Synth.Rate / 500);
        return d[a..(b + 1)];
    }

    static IEnumerable<float[]> SplitFile(string name) => Split(LoadEmbedded(name));

    /// All embedded sounds whose name starts with a prefix (e.g. "step_wood_"), in name order.
    static float[][] Prefixed(string prefix) => decoded.Keys.Where(k => k.StartsWith(prefix)).OrderBy(k => k).Select(k => decoded[k]).ToArray();

    /// Dev tool: cut long field recordings into single footsteps, once, ahead of time.
    /// Usage: IronCourt.exe --bake-steps <inDir> <outDir>
    ///   every sub-folder of inDir (e.g. "wood") becomes outDir/step_wood_NN.wav (16-bit, 48 kHz, mono)
    public static string Bake(string inDir, string outDir, int maxPerFile = 8)
    {
        Directory.CreateDirectory(outDir);
        var report = new System.Text.StringBuilder();
        foreach (var dir in Directory.GetDirectories(inDir).OrderBy(d => d))
        {
            string group = Path.GetFileName(dir);
            int n = 0;
            foreach (var file in Directory.GetFiles(dir).OrderBy(f => f))
            {
                var d = DecodeBytes(File.ReadAllBytes(file), Path.GetExtension(file));
                if (d == null) { report.AppendLine($"{group}: could not decode {Path.GetFileName(file)}"); continue; }
                float gpeak = 0; foreach (var v in d) gpeak = MathF.Max(gpeak, MathF.Abs(v));
                int taken = 0;
                foreach (var seg in Split(d))
                {
                    float p = 0; foreach (var v in seg) p = MathF.Max(p, MathF.Abs(v));
                    float minPeak = group.StartsWith("land") ? 0.06f : 0.25f;
                    if (p < gpeak * minPeak) continue;               // skip faint / partial steps
                    WriteWav16(Path.Combine(outDir, $"step_{group}_{n:00}.wav"), Normalize(seg, 0.9f));
                    n++;
                    if (++taken >= maxPerFile) break;
                }
            }
            report.AppendLine($"{group}: {n} steps");
        }
        return report.ToString();
    }

    static void WriteWav16(string path, float[] d)
    {
        using var f = new BinaryWriter(File.Create(path));
        int bytes = d.Length * 2;
        f.Write(System.Text.Encoding.ASCII.GetBytes("RIFF")); f.Write(36 + bytes); f.Write(System.Text.Encoding.ASCII.GetBytes("WAVE"));
        f.Write(System.Text.Encoding.ASCII.GetBytes("fmt ")); f.Write(16); f.Write((short)1); f.Write((short)1);
        f.Write(Synth.Rate); f.Write(Synth.Rate * 2); f.Write((short)2); f.Write((short)16);
        f.Write(System.Text.Encoding.ASCII.GetBytes("data")); f.Write(bytes);
        foreach (var v in d) f.Write((short)Math.Clamp(MathF.Round(v * 32767f), -32768, 32767));
    }

    /// Cut a recording that holds several footsteps in a row into single steps.
    static IEnumerable<float[]> Split(float[] d)
    {
        if (d == null) yield break;
        int win = Synth.Rate / 100;           // 10 ms
        int n = d.Length / win;
        var env = new float[n];
        float max = 0;
        for (int k = 0; k < n; k++)
        {
            float sum = 0;
            for (int i = 0; i < win; i++) { float v = d[k * win + i]; sum += v * v; }
            env[k] = MathF.Sqrt(sum / win);
            max = MathF.Max(max, env[k]);
        }
        // A step is a sharp rise in loudness (transient), not just "sound after silence":
        // that way steps in rustling grass or reverberant rooms are still found.
        var onsets = new List<int>();
        for (int k = 5; k < n; k++)
        {
            float before = float.MaxValue;
            for (int j = k - 5; j < k; j++) before = MathF.Min(before, env[j]);
            bool loudEnough = env[k] > max * 0.18f;
            bool sharpRise = env[k] > (before + max * 0.01f) * 2.2f;
            if (loudEnough && sharpRise && (onsets.Count == 0 || k - onsets[^1] > 25)) onsets.Add(k);
        }
        if (onsets.Count <= 1)
        {
            if (d.Length < Synth.Rate * 3 / 2) yield return d;   // short file = one step; long ones without clear steps are skipped
            yield break;
        }
        for (int o = 0; o < onsets.Count; o++)
        {
            int start = Math.Max(0, onsets[o] * win - win);
            int end = o + 1 < onsets.Count ? onsets[o + 1] * win - win : Math.Min(d.Length, start + Synth.Rate * 2 / 5);
            end = Math.Min(end, start + Synth.Rate * 2 / 5);
            if (end - start < Synth.Rate / 20) continue;
            var seg = d[start..end];
            int fade = Math.Min(seg.Length / 4, Synth.Rate / 50);
            for (int i = 0; i < fade; i++) seg[seg.Length - 1 - i] *= i / (float)fade;
            yield return seg;
        }
    }

    static float[][] Steps(IEnumerable<float[]> steps) => steps.Where(s => s != null && s.Length > 0).Select(s => Normalize(s, 0.6f)).ToArray();

    static float[] Normalize(float[] d, float peak)
    {
        float m = 0; foreach (var v in d) m = MathF.Max(m, MathF.Abs(v));
        if (m < 1e-6f) return d;
        var o = new float[d.Length];
        float g = peak / m;
        for (int i = 0; i < d.Length; i++) o[i] = d[i] * g;
        return o;
    }

    static float[] LowPass(float[] d, float cutoff)
    {
        if (d == null) return null;
        var o = new float[d.Length];
        float a = MathF.Exp(-2f * MathF.PI * cutoff / Synth.Rate);
        float lp1 = 0, lp2 = 0;
        for (int i = 0; i < d.Length; i++)
        {
            lp1 = d[i] * (1 - a) + lp1 * a;
            lp2 = lp1 * (1 - a) + lp2 * a;
            o[i] = lp2;
        }
        return o;
    }

    /// Two-pole high-pass: strips the low "body" so a hit sounds padded/guarded.
    static float[] HighPass(float[] d, float cutoff)
    {
        if (d == null) return null;
        var o = new float[d.Length];
        float a = MathF.Exp(-2f * MathF.PI * cutoff / Synth.Rate);
        float lp1 = 0, lp2 = 0;
        for (int i = 0; i < d.Length; i++)
        {
            lp1 = d[i] * (1 - a) + lp1 * a;
            lp2 = lp1 * (1 - a) + lp2 * a;
            o[i] = d[i] - lp2;
        }
        return o;
    }

    static float[] Repitch(float[] d, float pitch)
    {
        if (MathF.Abs(pitch - 1f) < 0.001f) return d;
        int n = (int)(d.Length / pitch);
        var o = new float[n];
        for (int i = 0; i < n; i++)
        {
            float pos = i * pitch; int i0 = (int)pos; float f = pos - i0;
            float a = d[Math.Min(i0, d.Length - 1)], b = d[Math.Min(i0 + 1, d.Length - 1)];
            o[i] = a + (b - a) * f;
        }
        return o;
    }

    static float[] MixAt(float[] a, float[] b, float bGain, float bDelaySeconds = 0f)
    {
        if (b == null) return a;
        if (a == null) return b;
        int off = (int)(bDelaySeconds * Synth.Rate);
        var o = new float[Math.Max(a.Length, b.Length + off)];
        for (int i = 0; i < a.Length; i++) o[i] += a[i];
        for (int i = 0; i < b.Length; i++) o[i + off] += b[i] * bGain;
        return o;
    }
}
