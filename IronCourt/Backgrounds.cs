namespace IronCourt;

// Background sound library for stages. Every background is a real recording
// (BigSoundBank.com, CC0): a looping stereo bed plus occasional one-off sounds
// placed around the stage in 3D. Recordings are only decoded when chosen.
// The courtyard stage visuals are the only ones built so far; these are ready for future stages.
public sealed class StageSound
{
    public string Key, Name, Description;
    public Renderer.WeatherKind Weather;
    public float BedGain = 0.6f;
    public float ShotGain = 0.9f, ShotMin = 10f, ShotMax = 25f;
    public float ShotNear = 12f, ShotFar = 35f;    // distance band for one-off sounds (metres)
    public float[] L, R;
    public float[][] Shots = Array.Empty<float[]>();
    public bool Loaded;
}

public static class Backgrounds
{
    public static readonly StageSound[] All =
    {
        new() { Key = "courtyard", Name = "Night courtyard",
                Description = "Night countryside, wind in the grass, crickets, two crackling torches, owls, and a distant temple bell." },
        new() { Key = "storm", Name = "Thunderstorm", Weather = Renderer.WeatherKind.Rain, BedGain = 0.7f,
                ShotGain = 1.5f, ShotMin = 9f, ShotMax = 24f, ShotNear = 30f, ShotFar = 80f,
                Description = "Heavy rain and rolling thunder, with lightning flashes before each thunderclap." },
        new() { Key = "forest", Name = "Forest by day",
                Description = "Birdsong and wind in the trees, with crows, a robin and an owl." },
        new() { Key = "stream", Name = "Mountain stream",
                Description = "Water rushing over stones beside the fight, a robin now and then." },
        new() { Key = "waterfall", Name = "Waterfall",
                Description = "A small waterfall close by, crows in the distance." },
        new() { Key = "beach", Name = "Beach", BedGain = 0.65f,
                Description = "Small waves breaking on the sand." },
        new() { Key = "harbor", Name = "Fishing harbor", ShotGain = 1.3f, ShotNear = 40f, ShotFar = 90f, ShotMin = 25f, ShotMax = 50f,
                Description = "Water lapping, boats and gulls, and a ship's horn far out." },
        new() { Key = "city", Name = "City street",
                Description = "Traffic and passers-by, a dog barking down the street." },
        new() { Key = "arena", Name = "Arena crowd", ShotGain = 1.1f, ShotNear = 8f, ShotFar = 15f, ShotMin = 20f, ShotMax = 40f,
                Description = "A crowd waiting around the ring. They applaud and blow air horns at knockouts." },
        new() { Key = "market", Name = "Market",
                Description = "Stalls and chatter, and a rooster." },
        new() { Key = "cave", Name = "Cave", ShotGain = 0.8f, ShotNear = 6f, ShotFar = 20f, ShotMin = 6f, ShotMax = 16f,
                Description = "Dripping water and echoes, with rattling chains and bats." },
        new() { Key = "desert", Name = "Desert heat",
                Description = "Heat and stillness, a crow calling overhead." },
        new() { Key = "swamp", Name = "Swamp at night",
                Description = "Frogs and toads singing around a pond." },
        new() { Key = "factory", Name = "Factory",
                Description = "Machinery running, steam hisses and a work bell." },
        new() { Key = "snow", Name = "Snowy mountain", Weather = Renderer.WeatherKind.Snow, BedGain = 0.7f, ShotNear = 30f, ShotFar = 70f,
                Description = "Howling mountain wind and falling snow, sled dogs far off." },
        new() { Key = "church", Name = "Church square", ShotGain = 1.2f, ShotNear = 30f, ShotFar = 60f, ShotMin = 30f, ShotMax = 60f,
                Description = "A quiet square, the church bell rings now and then." },
    };

    public static void Load(StageSound s)
    {
        if (s.Loaded || s.Key == "courtyard") { s.Loaded = true; return; }
        (s.L, s.R) = Sfx.LoadStereoBed($"amb_{s.Key}_bed.ogg", 90f);
        var shots = new List<float[]>();
        for (int i = 1; Sfx.HasResource($"amb_{s.Key}_shot_{i}.ogg"); i++)
        {
            var d = Sfx.Prepare(Sfx.LoadMono($"amb_{s.Key}_shot_{i}.ogg"), 12f, 1.5f);
            if (d != null) shots.Add(d);
        }
        s.Shots = shots.ToArray();
        s.Loaded = true;
    }

    /// Free a background that isn't playing any more.
    public static void Unload(StageSound s)
    {
        if (s.Key == "courtyard") return;
        s.L = s.R = null; s.Shots = Array.Empty<float[]>(); s.Loaded = false;
    }
}
