namespace IronCourt;

// Procedural sound design. Everything is generated at startup, so the game
// ships with no audio files. Swap any of these for recorded samples later.
public static class Synth
{
    public const int Rate = 48000;
    const float TwoPi = MathF.PI * 2f;

    static float[] Buf(float seconds) => new float[(int)(seconds * Rate)];
    static float Env(float t, float decay) => MathF.Exp(-t / decay);

    // --- Small DSP helpers -------------------------------------------------
    struct OnePole
    {
        float y;
        public float Lp(float x, float cutoff) { float a = 1f - MathF.Exp(-TwoPi * cutoff / Rate); y += a * (x - y); return y; }
        public float Hp(float x, float cutoff) => x - Lp(x, cutoff);
    }

    struct Biquad
    {
        float b0, b1, b2, a1, a2, x1, x2, y1, y2;
        public void BandPass(float freq, float q)
        {
            float w = TwoPi * freq / Rate, alpha = MathF.Sin(w) / (2 * q), a0 = 1 + alpha;
            b0 = alpha / a0; b1 = 0; b2 = -alpha / a0; a1 = -2 * MathF.Cos(w) / a0; a2 = (1 - alpha) / a0;
        }
        public void LowPass(float freq, float q)
        {
            float w = TwoPi * freq / Rate, alpha = MathF.Sin(w) / (2 * q), c = MathF.Cos(w), a0 = 1 + alpha;
            b0 = (1 - c) / 2 / a0; b1 = (1 - c) / a0; b2 = b0; a1 = -2 * c / a0; a2 = (1 - alpha) / a0;
        }
        public float Run(float x)
        {
            float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1; x1 = x; y2 = y1; y1 = y; return y;
        }
    }

    static float Noise(Random r) => (float)(r.NextDouble() * 2 - 1);

    static void Normalize(float[] d, float peak)
    {
        float m = 0; foreach (var v in d) m = MathF.Max(m, MathF.Abs(v));
        if (m < 1e-6f) return;
        float g = peak / m; for (int i = 0; i < d.Length; i++) d[i] *= g;
    }

    static void FadeEdges(float[] d, float inSec, float outSec)
    {
        int a = (int)(inSec * Rate), b = (int)(outSec * Rate);
        for (int i = 0; i < a && i < d.Length; i++) d[i] *= i / (float)a;
        for (int i = 0; i < b && i < d.Length; i++) d[d.Length - 1 - i] *= i / (float)b;
    }

    // Pitch-swept sine "thump" (the body of an impact).
    static void AddThump(float[] d, float f0, float f1, float sweep, float decay, float gain, int offset = 0)
    {
        float phase = 0;
        for (int i = offset; i < d.Length; i++)
        {
            float t = (i - offset) / (float)Rate;
            float f = f1 + (f0 - f1) * MathF.Exp(-t / sweep);
            phase += TwoPi * f / Rate;
            d[i] += MathF.Sin(phase) * Env(t, decay) * gain;
        }
    }

    // --- Hits ----------------------------------------------------------------
    public static float[] HitLight(int seed)
    {
        var r = new Random(seed);
        var d = Buf(0.28f);
        float pitch = 0.9f + (float)r.NextDouble() * 0.2f;
        AddThump(d, 260 * pitch, 95 * pitch, 0.02f, 0.06f, 0.9f);
        var hp = new OnePole(); var bp = new Biquad(); bp.BandPass(2600 * pitch, 1.1f);
        var lp = new OnePole();
        for (int i = 0; i < d.Length; i++)
        {
            float t = i / (float)Rate, n = Noise(r);
            d[i] += hp.Hp(n, 1800) * Env(t, 0.012f) * 0.9f;                 // snap
            d[i] += bp.Run(n) * Env(t, 0.035f) * 1.8f;                       // slap
            d[i] += lp.Lp(n, 900) * Env(t, 0.05f) * 0.8f;                     // cloth/body
            d[i] = MathF.Tanh(d[i] * 1.6f);
        }
        Normalize(d, 0.95f);
        return d;
    }

    public static float[] HitHeavy(int seed)
    {
        var r = new Random(seed);
        var d = Buf(0.65f);
        float pitch = 0.92f + (float)r.NextDouble() * 0.16f;
        AddThump(d, 170 * pitch, 42 * pitch, 0.05f, 0.22f, 1.2f);
        AddThump(d, 90 * pitch, 55 * pitch, 0.1f, 0.3f, 0.6f);
        var hp = new OnePole(); var lp = new OnePole(); var bp = new Biquad(); bp.BandPass(1700 * pitch, 0.8f);
        for (int i = 0; i < d.Length; i++)
        {
            float t = i / (float)Rate, n = Noise(r);
            d[i] += hp.Hp(n, 2500) * Env(t, 0.008f) * 1.0f;                  // crack
            d[i] += bp.Run(n) * Env(t, 0.06f) * 2.2f;                        // crunch
            d[i] += lp.Lp(n, 500) * Env(t, 0.12f) * 1.4f;                     // weight
            d[i] = MathF.Tanh(d[i] * 2.4f);
        }
        Normalize(d, 1.0f);
        return d;
    }

    public static float[] Block(int seed)
    {
        var r = new Random(seed);
        var d = Buf(0.25f);
        float pitch = 0.95f + (float)r.NextDouble() * 0.1f;
        AddThump(d, 300 * pitch, 160 * pitch, 0.01f, 0.03f, 0.7f);
        var bp = new Biquad(); bp.BandPass(1500 * pitch, 3.5f);
        var bp2 = new Biquad(); bp2.BandPass(3800 * pitch, 5f);
        for (int i = 0; i < d.Length; i++)
        {
            float t = i / (float)Rate, n = Noise(r);
            d[i] += bp.Run(n) * Env(t, 0.03f) * 3.0f;
            d[i] += bp2.Run(n) * Env(t, 0.015f) * 2.0f;
            d[i] += MathF.Sin(TwoPi * 720 * pitch * t) * Env(t, 0.025f) * 0.35f;
            d[i] = MathF.Tanh(d[i] * 1.4f);
        }
        Normalize(d, 0.8f);
        return d;
    }

    public static float[] Whoosh(int seed, bool heavy)
    {
        var r = new Random(seed);
        float len = heavy ? 0.26f : 0.16f;
        var d = Buf(len);
        var bp = new Biquad();
        float lo = heavy ? 350 : 700, hi = heavy ? 1400 : 2600;
        for (int i = 0; i < d.Length; i++)
        {
            float x = i / (float)d.Length;
            float shape = MathF.Sin(MathF.PI * MathF.Pow(x, 0.6f));
            float f = lo + (hi - lo) * MathF.Sin(MathF.PI * x);
            if (i % 32 == 0) bp.BandPass(f, 1.6f);
            d[i] = bp.Run(Noise(r)) * shape * shape;
        }
        Normalize(d, heavy ? 0.6f : 0.45f);
        return d;
    }

    // --- Movement ------------------------------------------------------------
    public static float[] Footstep(int seed)
    {
        var r = new Random(seed);
        var d = Buf(0.22f);
        float pitch = 0.85f + (float)r.NextDouble() * 0.3f;
        AddThump(d, 140 * pitch, 70 * pitch, 0.01f, 0.03f, 0.8f);                 // heel
        int toe = (int)((0.035f + r.NextDouble() * 0.02f) * Rate);
        AddThump(d, 180 * pitch, 90 * pitch, 0.01f, 0.02f, 0.35f, toe);           // toe
        var lp = new OnePole(); var hp = new OnePole(); var bp = new Biquad(); bp.BandPass(3200 * pitch, 1.5f);
        for (int i = 0; i < d.Length; i++)
        {
            float t = i / (float)Rate, n = Noise(r);
            d[i] += lp.Lp(n, 600) * Env(t, 0.02f) * 0.9f;
            // gritty scuff on stone, slightly after the heel
            float ts = MathF.Max(0, t - 0.01f);
            float grit = (r.NextDouble() < 0.25 ? 1f : 0.2f) * bp.Run(n);
            d[i] += hp.Hp(grit, 1500) * Env(ts, 0.04f) * 0.6f * MathF.Min(1, t * 200);
        }
        FadeEdges(d, 0.001f, 0.02f);
        Normalize(d, 0.55f);
        return d;
    }

    public static float[] Land(int seed)
    {
        var r = new Random(seed);
        var d = Buf(0.35f);
        AddThump(d, 120, 50, 0.03f, 0.08f, 1.0f);
        AddThump(d, 150, 60, 0.02f, 0.05f, 0.5f, (int)(0.025f * Rate));
        var lp = new OnePole(); var bp = new Biquad(); bp.BandPass(2500, 1.2f);
        for (int i = 0; i < d.Length; i++)
        {
            float t = i / (float)Rate, n = Noise(r);
            d[i] += lp.Lp(n, 700) * Env(t, 0.04f) * 0.8f + bp.Run(n) * Env(t, 0.06f) * 0.7f;
        }
        Normalize(d, 0.7f);
        return d;
    }

    public static float[] BodyFall(int seed)
    {
        var r = new Random(seed);
        var d = Buf(1.1f);
        AddThump(d, 110, 38, 0.05f, 0.25f, 1.2f);
        AddThump(d, 95, 40, 0.04f, 0.15f, 0.6f, (int)(0.22f * Rate));
        AddThump(d, 90, 45, 0.04f, 0.1f, 0.3f, (int)(0.38f * Rate));
        var lp = new OnePole(); var bp = new Biquad(); bp.BandPass(1800, 0.8f);
        for (int i = 0; i < d.Length; i++)
        {
            float t = i / (float)Rate, n = Noise(r);
            d[i] += lp.Lp(n, 400) * Env(t, 0.15f) * 1.2f + bp.Run(n) * Env(t, 0.1f) * 0.8f;
            d[i] = MathF.Tanh(d[i] * 1.5f);
        }
        Normalize(d, 0.95f);
        return d;
    }

    public static float[] KoBoom()
    {
        var r = new Random(77);
        var d = Buf(2.2f);
        AddThump(d, 120, 30, 0.15f, 0.7f, 1.4f);
        var lp = new OnePole(); var hp = new OnePole();
        for (int i = 0; i < d.Length; i++)
        {
            float t = i / (float)Rate, n = Noise(r);
            d[i] += lp.Lp(n, 300) * Env(t, 0.5f) * 1.5f + hp.Hp(n, 3000) * Env(t, 0.01f);
            d[i] = MathF.Tanh(d[i] * 1.8f);
        }
        Normalize(d, 1.0f);
        return d;
    }

    // --- Bells & UI -----------------------------------------------------------
    public static float[] Bell(float f, float seconds, float bright)
    {
        var d = Buf(seconds);
        float[] ratios = { 0.5f, 1f, 1.19f, 1.56f, 2.0f, 2.51f, 2.66f, 3.01f, 4.1f };
        float[] amps = { 0.35f, 1f, 0.55f, 0.4f, 0.5f, 0.25f, 0.2f, 0.18f, 0.12f };
        for (int k = 0; k < ratios.Length; k++)
        {
            float fk = f * ratios[k], amp = amps[k] * (k > 3 ? bright : 1f);
            float decay = seconds * 0.45f / MathF.Sqrt(ratios[k]);
            for (int i = 0; i < d.Length; i++)
            {
                float t = i / (float)Rate;
                d[i] += MathF.Sin(TwoPi * fk * t + k) * amp * Env(t, decay);
            }
        }
        FadeEdges(d, 0.002f, 0.1f);
        Normalize(d, 0.9f);
        return d;
    }

    public static float[] Tone(float f, float seconds, float decay)
    {
        var d = Buf(seconds);
        for (int i = 0; i < d.Length; i++)
        {
            float t = i / (float)Rate;
            d[i] = (MathF.Sin(TwoPi * f * t) + 0.3f * MathF.Sin(TwoPi * f * 2 * t)) * Env(t, decay);
        }
        FadeEdges(d, 0.002f, 0.01f);
        Normalize(d, 0.5f);
        return d;
    }

    // --- Ambience loops -------------------------------------------------------
    static float[] MakeLoop(float seconds, Func<int, float[]> gen)
    {
        int n = (int)(seconds * Rate), xf = Rate / 2;
        var raw = gen(n + xf);
        var d = new float[n];
        for (int i = 0; i < n; i++) d[i] = raw[i];
        for (int i = 0; i < xf; i++)
        {
            float a = i / (float)xf;
            d[i] = raw[i] * a + raw[n + i] * (1 - a);
        }
        return d;
    }

    public static float[] Wind(int seed) => MakeLoop(14f, n =>
    {
        var r = new Random(seed);
        var d = new float[n];
        float brown = 0; var bp = new Biquad(); var lp = new Biquad(); lp.LowPass(1200, 0.7f);
        float g1 = (float)r.NextDouble() * 6, g2 = (float)r.NextDouble() * 6;
        for (int i = 0; i < n; i++)
        {
            float t = i / (float)Rate;
            brown = (brown + Noise(r) * 0.02f) * 0.998f;
            float gust = 0.45f + 0.35f * MathF.Sin(t * 0.37f + g1) + 0.2f * MathF.Sin(t * 0.91f + g2);
            if (i % 64 == 0) bp.BandPass(260 + 380 * gust, 0.9f);
            float whistle = bp.Run(Noise(r)) * 0.25f * gust * gust;
            d[i] = lp.Run(brown * 6f * gust + whistle);
        }
        Normalize(d, 0.5f);
        return d;
    });

    public static float[] Crickets(int seed) => MakeLoop(9f, n =>
    {
        var r = new Random(seed);
        var d = new float[n];
        int bugs = 3;
        for (int b = 0; b < bugs; b++)
        {
            float f = 4200 + (float)r.NextDouble() * 900;
            float vol = 0.3f + (float)r.NextDouble() * 0.7f;
            int pos = r.Next(Rate);
            while (pos < n)
            {
                int pulses = 3 + r.Next(2);
                for (int p = 0; p < pulses; p++)
                {
                    int start = pos + p * (int)(0.028f * Rate), len = (int)(0.018f * Rate);
                    for (int i = 0; i < len && start + i < n; i++)
                    {
                        float t = i / (float)Rate, e = MathF.Sin(MathF.PI * i / len);
                        d[start + i] += MathF.Sin(TwoPi * f * t) * e * e * vol;
                    }
                }
                pos += (int)((0.35f + r.NextDouble() * 0.9f) * Rate);
            }
        }
        Normalize(d, 0.25f);
        return d;
    });

    public static float[] Fire(int seed) => MakeLoop(7f, n =>
    {
        var r = new Random(seed);
        var d = new float[n];
        var lp = new Biquad(); lp.LowPass(380, 0.8f);
        var hp = new OnePole();
        for (int i = 0; i < n; i++)
        {
            float t = i / (float)Rate;
            float flutter = 0.6f + 0.4f * MathF.Sin(t * 7.3f) * MathF.Sin(t * 2.1f + 1);
            d[i] += lp.Run(Noise(r)) * 1.2f * flutter;
        }
        // crackles: tiny filtered pops
        int pops = (int)(n / (float)Rate * 18);
        for (int k = 0; k < pops; k++)
        {
            int at = r.Next(n);
            float amp = (float)Math.Pow(r.NextDouble(), 2.5) * 1.4f;
            int len = (int)((0.002f + r.NextDouble() * 0.006f) * Rate);
            for (int i = 0; i < len && at + i < n; i++)
                d[at + i] += hp.Hp(Noise(r), 1200) * amp * MathF.Exp(-i / (len * 0.3f));
        }
        Normalize(d, 0.5f);
        return d;
    });
}
