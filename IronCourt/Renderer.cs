using System.Numerics;
using Raylib_cs;
using static Raylib_cs.Raylib;

namespace IronCourt;

public struct Look
{
    public string Name;
    public Color Gi, GiDark, Skin, Hair, Band, Hands, Feet, Accent;
}

public struct Pose
{
    public float Lean, Shift, Fall, HeadTilt;
    public float NS, NE, FS, FE;   // near/far arm: shoulder angle, elbow bend
    public float NH, NK, FH, FK;   // near/far leg: hip angle, knee bend

    public static Pose Lerp(in Pose a, in Pose b, float t)
    {
        float L(float x, float y) => x + (y - x) * t;
        return new Pose
        {
            Lean = L(a.Lean, b.Lean), Shift = L(a.Shift, b.Shift), Fall = L(a.Fall, b.Fall), HeadTilt = L(a.HeadTilt, b.HeadTilt),
            NS = L(a.NS, b.NS), NE = L(a.NE, b.NE), FS = L(a.FS, b.FS), FE = L(a.FE, b.FE),
            NH = L(a.NH, b.NH), NK = L(a.NK, b.NK), FH = L(a.FH, b.FH), FK = L(a.FK, b.FK),
        };
    }

    public static readonly Pose Stance = new Pose
    {
        Lean = 0.08f, NS = 0.85f, NE = 1.75f, FS = 0.55f, FE = 2.0f,
        NH = 0.38f, NK = 0.5f, FH = -0.32f, FK = 0.35f,
    };
}

public sealed unsafe class Renderer
{
    // ---- GPU resources ----
    Shader lit;
    int locViewPos, locSunDir, locSunColor, locSkyAmb, locGroundAmb, locRim, locPointCount, locPointPos, locPointColor, locPointRange;
    int locFogColor, locFogDensity, locEmissive, locTiling, locSpecPower, locSpecStrength;
    Model mCube, mSphere, mCyl, mCone, mShadow;
    Texture2D texStone, texGlow, texShadow, texWhite;

    // Floor zones come from Stage.Zones, the same layout the simulation uses for footstep sounds,
    // so what you see is what you hear.
    struct SurfMat { public Model Model; public float TileSize, SpecPow, SpecStr; public Color Tint; }
    readonly SurfMat[] surf = new SurfMat[Stage.SurfaceCount];
    const float FloorZ0 = -20f, FloorZ1 = 12f;
    public Font Font;
    bool fontLoaded;

    // ---- scene state ----
    public Camera3D Cam;
    float camX, camZ = 8f, camY = 1.6f;
    float shake, zoomPunch;
    readonly Random rng = new(7);
    float time;
    readonly Pose[] poses = { Pose.Stance, Pose.Stance };
    readonly float[] flash = new float[2];
    readonly float[] shownHealth = { 1000, 1000 };
    readonly float[] trailHealth = { 1000, 1000 };
    readonly float[] trailDelay = new float[2];
    readonly float[] comboShow = new float[2];
    readonly int[] comboCount = new int[2];

    struct Particle { public Vector3 P, V; public float Life, Max, Size, Grav, Drag; public Color C; public bool Add; }
    readonly List<Particle> particles = new();
    struct FlashLight { public Vector3 P; public Vector3 C; public float Life, Max, Range; }
    readonly List<FlashLight> flashLights = new();
    readonly Vector2[] stars;
    readonly float[] starPhase;
    float emberTimer;

    // announcer text
    string bigText = ""; float bigTime, bigDur; Color bigColor = Color.White;
    string subText = ""; float subTime;

    static readonly Vector3 FogLinear = new(0.045f, 0.055f, 0.10f);
    public static readonly Vector3[] BrazierPos = { new(-5.4f, 0, -3.4f), new(5.4f, 0, -3.4f) };
    static readonly Vector3[] LanternPos = { new(-10f, 3.3f, -8.3f), new(10f, 3.3f, -8.3f), new(-14f, 3.3f, -8.3f), new(14f, 3.3f, -8.3f) };
    readonly List<(Vector3 pos, Vector3 scale, Color c)> mountains = new();
    readonly List<(Vector3 pos, float h, float r)> trees = new();
    readonly List<(Vector3 pos, float h, float r)> tufts = new();
    readonly List<(Vector3 pos, Vector3 s)> pebbles = new();

    public Renderer()
    {
        var r = new Random(3);
        stars = new Vector2[260];
        starPhase = new float[stars.Length];
        for (int i = 0; i < stars.Length; i++)
        {
            stars[i] = new Vector2((float)r.NextDouble(), (float)Math.Pow(r.NextDouble(), 1.4) * 0.55f);
            starPhase[i] = (float)r.NextDouble() * 10;
        }
        for (int i = 0; i < 9; i++)
        {
            float x = -110 + i * 28 + (float)r.NextDouble() * 14;
            float h = 22 + (float)r.NextDouble() * 22;
            mountains.Add((new Vector3(x, -2, -95 - (float)r.NextDouble() * 30), new Vector3(28 + (float)r.NextDouble() * 18, h, 28), new Color(28, 34, 56, 255)));
        }
        // decorations scattered everywhere; only the ones on a matching surface are drawn
        for (int i = 0; i < 260; i++)
        {
            float x = -24f + (float)r.NextDouble() * 48f;
            float z = (float)r.NextDouble() < 0.5f ? -1.2f - (float)r.NextDouble() * 7f : 1.0f + (float)r.NextDouble() * 3f;
            tufts.Add((new Vector3(x, 0, z), 0.12f + (float)r.NextDouble() * 0.18f, 0.06f + (float)r.NextDouble() * 0.06f));
        }
        for (int i = 0; i < 260; i++)
        {
            float x = -24f + (float)r.NextDouble() * 48f;
            float z = (float)r.NextDouble() < 0.5f ? -0.9f - (float)r.NextDouble() * 6f : 0.8f + (float)r.NextDouble() * 3f;
            float s = 0.03f + (float)r.NextDouble() * 0.05f;
            pebbles.Add((new Vector3(x, s * 0.4f, z), new Vector3(s * 1.3f, s * 0.6f, s)));
        }
        for (int i = 0; i < 22; i++)
        {
            float x = -34 + i * 3.2f + (float)r.NextDouble() * 2f;
            if (Math.Abs(x) < 5) continue;
            trees.Add((new Vector3(x, 0, -14 - (float)r.NextDouble() * 6), 6.5f + (float)r.NextDouble() * 4f, 1.4f + (float)r.NextDouble() * 0.8f));
        }
    }

    // =====================================================================
    // Setup
    // =====================================================================
    public void Load()
    {
        lit = LoadShaderFromMemory(VertexShader, FragmentShader);
        lit.Locs[(int)ShaderLocationIndex.MatrixModel] = GetShaderLocation(lit, "matModel");
        lit.Locs[(int)ShaderLocationIndex.MatrixNormal] = GetShaderLocation(lit, "matNormal");
        locViewPos = GetShaderLocation(lit, "viewPos");
        locSunDir = GetShaderLocation(lit, "sunDir");
        locSunColor = GetShaderLocation(lit, "sunColor");
        locSkyAmb = GetShaderLocation(lit, "skyAmb");
        locGroundAmb = GetShaderLocation(lit, "groundAmb");
        locRim = GetShaderLocation(lit, "rimColor");
        locPointCount = GetShaderLocation(lit, "pointCount");
        locPointPos = GetShaderLocation(lit, "pointPos");
        locPointColor = GetShaderLocation(lit, "pointColor");
        locPointRange = GetShaderLocation(lit, "pointRange");
        locFogColor = GetShaderLocation(lit, "fogColor");
        locFogDensity = GetShaderLocation(lit, "fogDensity");
        locEmissive = GetShaderLocation(lit, "emissive");
        locTiling = GetShaderLocation(lit, "tiling");
        locSpecPower = GetShaderLocation(lit, "specPower");
        locSpecStrength = GetShaderLocation(lit, "specStrength");

        SetShaderValue(lit, locSunDir, Vector3.Normalize(new Vector3(0.45f, -0.75f, -0.55f)), ShaderUniformDataType.Vec3);
        SetShaderValue(lit, locSunColor, new Vector3(0.50f, 0.58f, 0.85f), ShaderUniformDataType.Vec3);
        SetShaderValue(lit, locSkyAmb, new Vector3(0.10f, 0.12f, 0.21f), ShaderUniformDataType.Vec3);
        SetShaderValue(lit, locGroundAmb, new Vector3(0.07f, 0.055f, 0.05f), ShaderUniformDataType.Vec3);
        SetShaderValue(lit, locRim, new Vector3(0.22f, 0.28f, 0.45f), ShaderUniformDataType.Vec3);
        SetShaderValue(lit, locFogColor, FogLinear, ShaderUniformDataType.Vec3);
        SetShaderValue(lit, locFogDensity, 0.017f, ShaderUniformDataType.Float);
        Tile(1, 1);
        SetShaderValue(lit, locEmissive, Vector3.Zero, ShaderUniformDataType.Vec3);
        Spec(16, 0.15f);

        mCube = LitModel(GenMeshCube(1, 1, 1));
        mSphere = LitModel(GenMeshSphere(1, 20, 24));
        mCyl = LitModel(GenMeshCylinder(1, 1, 20));
        mCone = LitModel(GenMeshCone(1, 1, 24));
        texStone = MakeStoneTexture(1024);
        // one material per floor surface (Surface enum order), tile size in metres, tint, specular power/strength
        void S(Surface s, Texture2D tex, float tile, Color tint, float sp, float ss) => surf[(int)s] = Material(tex, tile, tint, sp, ss);
        S(Surface.Grass, MakeTexture(512, GrassPixel), 2.0f, new Color(150, 160, 140, 255), 8, 0.05f);
        S(Surface.Dirt, MakeTexture(512, DirtPixel), 2.0f, new Color(160, 150, 140, 255), 10, 0.06f);
        S(Surface.Gravel, MakeTexture(512, GravelPixel), 1.5f, new Color(170, 165, 160, 255), 16, 0.15f);
        S(Surface.Water, MakeTexture(512, WaterPixel), 3.0f, new Color(150, 170, 190, 255), 140, 1.4f);
        S(Surface.Stone, texStone, 4.0f, new Color(150, 145, 140, 255), 40, 0.45f);
        S(Surface.Metal, MakeTexture(512, MetalPixel), 1.0f, new Color(160, 160, 165, 255), 70, 0.9f);
        S(Surface.Wood, MakeTexture(1024, WoodPixel), 2.4f, new Color(165, 150, 140, 255), 26, 0.3f);
        S(Surface.Sand, MakeTexture(512, SandPixel), 2.0f, new Color(175, 165, 150, 255), 10, 0.05f);
        S(Surface.Snow, MakeTexture(512, SnowPixel), 2.5f, new Color(200, 205, 215, 255), 30, 0.25f);
        S(Surface.Mud, MakeTexture(512, MudPixel), 2.0f, new Color(150, 140, 130, 255), 80, 0.7f);
        S(Surface.Tile, MakeTexture(512, TilePixel), 1.6f, new Color(170, 170, 175, 255), 90, 0.8f);
        texGlow = MakeRadial(128, 2.2f, true);
        texShadow = MakeRadial(128, 0.9f, false);
        Image w = GenImageColor(4, 4, Color.White); texWhite = LoadTextureFromImage(w); UnloadImage(w);

        mShadow = LoadModelFromMesh(GenMeshPlane(1, 1, 1, 1));
        mShadow.Materials[0].Maps[(int)MaterialMapIndex.Albedo].Texture = texShadow;

        string fontPath = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Fonts), "segoeuib.ttf");
        if (File.Exists(fontPath))
        {
            Font = LoadFontEx(fontPath, 96, null, 0);
            GenTextureMipmaps(ref Font.Texture);
            SetTextureFilter(Font.Texture, TextureFilter.Trilinear);
            fontLoaded = true;
        }
        else Font = GetFontDefault();
    }

    void Tile(float x, float y) => SetShaderValue(lit, locTiling, new Vector2(x, y), ShaderUniformDataType.Vec2);

    SurfMat Material(Texture2D tex, float tile, Color tint, float specPow, float specStr)
    {
        var m = LitModel(GenMeshPlane(1, 1, 4, 4));   // unit plane, scaled per zone when drawn
        m.Materials[0].Maps[(int)MaterialMapIndex.Albedo].Texture = tex;
        return new SurfMat { Model = m, TileSize = tile, Tint = tint, SpecPow = specPow, SpecStr = specStr };
    }

    static Texture2D MakeTexture(int size, Func<int, int, int, Color> pixel)
    {
        Image img = GenImageColor(size, size, Color.Black);
        var pixels = new Color[size * size];
        Parallel.For(0, size, y => { for (int x = 0; x < size; x++) pixels[y * size + x] = pixel(x, y, size); });
        Color* px = (Color*)img.Data;
        for (int i = 0; i < pixels.Length; i++) px[i] = pixels[i];
        Texture2D t = LoadTextureFromImage(img);
        UnloadImage(img);
        GenTextureMipmaps(ref t);
        SetTextureFilter(t, TextureFilter.Anisotropic16X);
        SetTextureWrap(t, TextureWrap.Repeat);
        return t;
    }

    static byte B(float v) => (byte)Math.Clamp(v * 255, 0, 255);

    // Tileable noise: wraps by sampling on a torus-like grid of the given period.
    static float TileNoise(float x, float y, float period, int seed)
    {
        float s = 0, amp = 0.5f, f = 1;
        for (int o = 0; o < 4; o++)
        {
            float p = period * f;
            float nx = x * f, ny = y * f;
            int xi = (int)MathF.Floor(nx), yi = (int)MathF.Floor(ny);
            float fx = nx - xi, fy = ny - yi;
            fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
            int P = (int)p;
            float a = Hash(xi % P, yi % P, seed + o), b = Hash((xi + 1) % P, yi % P, seed + o);
            float c = Hash(xi % P, (yi + 1) % P, seed + o), d = Hash((xi + 1) % P, (yi + 1) % P, seed + o);
            s += (a + (b - a) * fx + (c - a) * fy + (a - b - c + d) * fx * fy) * amp;
            amp *= 0.5f; f *= 2;
        }
        return s;
    }

    static Color GrassPixel(int x, int y, int size)
    {
        float u = x / (float)size * 16, v = y / (float)size * 16;
        float n = TileNoise(u, v, 16, 41);
        float blades = Hash(x, y / 3, 5);                 // short vertical blade streaks
        float clump = TileNoise(u * 0.25f, v * 0.25f, 4, 77);
        float l = 0.16f + n * 0.16f + blades * 0.08f;
        return new Color(B(l * 0.55f + clump * 0.05f), B(l * 1.05f + 0.04f), B(l * 0.42f), (byte)255);
    }

    static Color GravelPixel(int x, int y, int size)
    {
        // pebbles: cellular pattern of small stones with dark gaps
        float u = x / (float)size * 28, v = y / (float)size * 28;
        int cx = (int)MathF.Floor(u), cy = (int)MathF.Floor(v);
        float best = 9, second = 9; int bx = 0, by = 0;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
            {
                int gx = cx + dx, gy = cy + dy;
                int wx = ((gx % 28) + 28) % 28, wy = ((gy % 28) + 28) % 28;
                float px = gx + Hash(wx, wy, 3), py = gy + Hash(wx, wy, 4);
                float dd = (u - px) * (u - px) + (v - py) * (v - py);
                if (dd < best) { second = best; best = dd; bx = wx; by = wy; } else if (dd < second) second = dd;
            }
        float edge = MathF.Sqrt(second) - MathF.Sqrt(best);
        float shade = 0.32f + Hash(bx, by, 9) * 0.3f;
        float gap = Math.Clamp(edge * 6, 0, 1);
        float l = shade * (0.35f + 0.65f * gap) * (0.9f + TileNoise(u, v, 28, 12) * 0.2f);
        float warm = Hash(bx, by, 11) * 0.05f;
        return new Color(B(l + warm), B(l + warm * 0.6f), B(l * 0.95f), (byte)255);
    }

    static Color WoodPixel(int x, int y, int size)
    {
        // planks run left-right (along the fight line), 8 planks per texture
        int planks = 8, ph = size / planks;
        int plank = y / ph;
        float py = (y % ph) / (float)ph;
        float offset = Hash(plank, 0, 21) * size;
        float u = ((x + offset) % size) / size;
        float grain = MathF.Sin((u * 40 + TileNoise(u * 8, py * 2, 8, plank) * 6) * MathF.PI) * 0.5f + 0.5f;
        float tone = 0.3f + Hash(plank, 1, 22) * 0.12f;
        float l = tone * (0.85f + grain * 0.18f);
        float seam = MathF.Min(py, 1 - py) < 0.035f ? 0.35f : 1f;
        // board ends (butt joints) once per texture width, at random spots per plank
        float joint = MathF.Abs(((x + offset) % size) - size * 0.5f) < 2.5f ? 0.4f : 1f;
        l *= seam * joint;
        return new Color(B(l * 1.25f), B(l * 0.86f), B(l * 0.55f), (byte)255);
    }

    static Color DirtPixel(int x, int y, int size)
    {
        float u = x / (float)size * 12, v = y / (float)size * 12;
        float n = TileNoise(u, v, 12, 51), fine = TileNoise(u * 4, v * 4, 48, 52);
        float crumbs = Hash(x / 3, y / 3, 53) > 0.93f ? 0.08f : 0f;   // small clods
        float l = 0.2f + n * 0.14f + fine * 0.08f + crumbs;
        return new Color(B(l * 1.15f), B(l * 0.88f), B(l * 0.62f), (byte)255);
    }

    static Color WaterPixel(int x, int y, int size)
    {
        // dark, glassy shallow water with gentle ripple bands and the stream bed showing through
        float u = x / (float)size * 6, v = y / (float)size * 6;
        float ripple = MathF.Sin((v * 2.2f + TileNoise(u, v, 6, 61) * 2.5f) * MathF.PI) * 0.5f + 0.5f;
        float bed = TileNoise(u * 2, v * 2, 12, 62);
        float l = 0.07f + ripple * 0.05f + bed * 0.05f;
        return new Color(B(l * 0.7f), B(l * 1.0f), B(l * 1.25f + 0.02f), (byte)255);
    }

    static Color MetalPixel(int x, int y, int size)
    {
        // iron drain grate: bars with dark slots between, rust speckle
        int cells = 8, cell = size / cells;
        float cx = (x % cell) / (float)cell, cy = (y % cell) / (float)cell;
        bool slot = cx > 0.18f && cx < 0.82f && cy > 0.12f && cy < 0.88f && ((int)(cy * 6) % 2 == 1);
        float brushed = Hash(x, y / 2, 71) * 0.06f;
        float rust = TileNoise(x / (float)size * 10, y / (float)size * 10, 10, 72);
        float l = slot ? 0.03f : 0.32f + brushed;
        float r = l + (slot ? 0 : rust * 0.08f), g = l + (slot ? 0 : rust * 0.03f);
        return new Color(B(r), B(g), B(l * 1.04f), (byte)255);
    }

    static Color SandPixel(int x, int y, int size)
    {
        // raked zen-garden sand: parallel furrows plus fine grain
        float v = y / (float)size;
        float furrow = MathF.Sin(v * MathF.PI * 2 * 14) * 0.5f + 0.5f;
        float grain = Hash(x, y, 81);
        float l = 0.52f + furrow * 0.1f + grain * 0.06f;
        return new Color(B(l * 1.05f), B(l * 0.96f), B(l * 0.8f), (byte)255);
    }

    static Color SnowPixel(int x, int y, int size)
    {
        float u = x / (float)size * 8, v = y / (float)size * 8;
        float n = TileNoise(u, v, 8, 91), sparkle = Hash(x, y, 92) > 0.995f ? 0.15f : 0f;
        float l = 0.78f + n * 0.12f + sparkle;
        return new Color(B(l * 0.95f), B(l * 0.97f), B(l * 1.02f), (byte)255);
    }

    static Color MudPixel(int x, int y, int size)
    {
        float u = x / (float)size * 8, v = y / (float)size * 8;
        float n = TileNoise(u, v, 8, 101), puddle = TileNoise(u * 0.5f, v * 0.5f, 4, 102);
        float l = 0.12f + n * 0.1f - (puddle > 0.62f ? 0.05f : 0f);
        return new Color(B(l * 1.1f), B(l * 0.85f), B(l * 0.6f), (byte)255);
    }

    static Color TilePixel(int x, int y, int size)
    {
        // polished square tiles with thin grout
        int tiles = 4, tile = size / tiles;
        float tx = (x % tile) / (float)tile, ty = (y % tile) / (float)tile;
        float edge = MathF.Min(MathF.Min(tx, 1 - tx), MathF.Min(ty, 1 - ty));
        float grout = edge < 0.02f ? 0.45f : 1f;
        float vein = TileNoise(x / (float)size * 6, y / (float)size * 6, 6, 111) * 0.06f;
        float l = (0.62f + Hash(x / tile, y / tile, 112) * 0.06f + vein) * grout;
        return new Color(B(l), B(l), B(l * 1.03f), (byte)255);
    }

    Model LitModel(Mesh mesh)
    {
        Model m = LoadModelFromMesh(mesh);
        m.Materials[0].Shader = lit;
        return m;
    }

    void Spec(float power, float strength)
    {
        SetShaderValue(lit, locSpecPower, power, ShaderUniformDataType.Float);
        SetShaderValue(lit, locSpecStrength, strength, ShaderUniformDataType.Float);
    }

    static float Hash(int x, int y, int seed)
    {
        uint h = (uint)(x * 374761393 + y * 668265263 + seed * 1442695041);
        h = (h ^ (h >> 13)) * 1274126177u;
        return ((h ^ (h >> 16)) & 0xFFFFFF) / (float)0xFFFFFF;
    }

    static float ValueNoise(float x, float y, int seed)
    {
        int xi = (int)MathF.Floor(x), yi = (int)MathF.Floor(y);
        float fx = x - xi, fy = y - yi;
        fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
        float a = Hash(xi, yi, seed), b = Hash(xi + 1, yi, seed), c = Hash(xi, yi + 1, seed), d = Hash(xi + 1, yi + 1, seed);
        return a + (b - a) * fx + (c - a) * fy + (a - b - c + d) * fx * fy;
    }

    static float Fbm(float x, float y, int seed)
    {
        float s = 0, amp = 0.5f;
        for (int o = 0; o < 5; o++) { s += ValueNoise(x, y, seed + o) * amp; x *= 2.03f; y *= 2.03f; amp *= 0.5f; }
        return s;
    }

    static Texture2D MakeStoneTexture(int size)
    {
        Image img = GenImageColor(size, size, Color.Black);
        Color* px = (Color*)img.Data;
        int tiles = 4, tile = size / tiles;
        for (int y = 0; y < size; y++)
        {
            int row = y / tile;
            int offset = (row % 2) * tile / 2;   // staggered rows
            for (int x = 0; x < size; x++)
            {
                int xx = (x + offset) % size;
                int col = xx / tile;
                float tx = (xx % tile) / (float)tile, ty = (y % tile) / (float)tile;
                float edge = MathF.Min(MathF.Min(tx, 1 - tx), MathF.Min(ty, 1 - ty));
                float tileVar = Hash(col, row, 9) * 0.25f + 0.85f;
                float n = Fbm(x / 64f, y / 64f, 3);
                float fine = Fbm(x / 9f, y / 9f, 17);
                float v = (0.38f + n * 0.35f + fine * 0.12f) * tileVar;
                float mortar = MathF.Min(1, edge / 0.018f);
                float ao = MathF.Min(1, edge / 0.06f) * 0.25f + 0.75f;
                v *= ao;
                v = v * mortar + 0.13f * (1 - mortar);
                float warm = Hash(col, row, 4) * 0.06f;
                byte r = (byte)Math.Clamp((v + warm) * 255, 0, 255);
                byte g = (byte)Math.Clamp((v + warm * 0.5f) * 248, 0, 255);
                byte b = (byte)Math.Clamp(v * 238, 0, 255);
                px[y * size + x] = new Color(r, g, b, (byte)255);
            }
        }
        Texture2D t = LoadTextureFromImage(img);
        UnloadImage(img);
        GenTextureMipmaps(ref t);
        SetTextureFilter(t, TextureFilter.Anisotropic16X);
        SetTextureWrap(t, TextureWrap.Repeat);
        return t;
    }

    static Texture2D MakeRadial(int size, float power, bool white)
    {
        Image img = GenImageColor(size, size, Color.Blank);
        Color* px = (Color*)img.Data;
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++)
            {
                float dx = (x + 0.5f) / size * 2 - 1, dy = (y + 0.5f) / size * 2 - 1;
                float d = MathF.Min(1, MathF.Sqrt(dx * dx + dy * dy));
                float a = MathF.Pow(1 - d, power);
                byte c = white ? (byte)255 : (byte)0;
                px[y * size + x] = new Color(c, c, c, (byte)(a * (white ? 255 : 235)));
            }
        Texture2D t = LoadTextureFromImage(img);
        UnloadImage(img);
        SetTextureFilter(t, TextureFilter.Bilinear);
        return t;
    }

    // =====================================================================
    // Events from the simulation (visual side)
    // =====================================================================
    public void OnHit(Vector3 p, bool heavy, bool blocked, int victim, int facing)
    {
        int count = blocked ? 10 : heavy ? 34 : 18;
        Color baseC = blocked ? new Color(150, 200, 255, 255) : new Color(255, 220, 140, 255);
        for (int i = 0; i < count; i++)
        {
            var dir = new Vector3((float)rng.NextDouble() * 2 - 1, (float)rng.NextDouble() * 2 - 0.6f, (float)rng.NextDouble() * 2 - 1);
            dir.X += facing * 1.2f;
            float speed = (heavy ? 7f : 4.5f) * (0.4f + (float)rng.NextDouble());
            particles.Add(new Particle
            {
                P = p, V = Vector3.Normalize(dir) * speed, Life = 0, Max = 0.18f + (float)rng.NextDouble() * 0.25f,
                Size = 0.05f + (float)rng.NextDouble() * 0.06f, Grav = 9f, Drag = 3f, C = baseC, Add = true,
            });
        }
        particles.Add(new Particle { P = p, Max = heavy ? 0.16f : 0.1f, Size = heavy ? 1.8f : 1.0f, C = blocked ? new Color(120, 170, 255, 255) : new Color(255, 240, 200, 255), Add = true });
        flashLights.Add(new FlashLight { P = p + new Vector3(0, 0, 0.6f), C = blocked ? new Vector3(1.2f, 1.6f, 3f) : new Vector3(4f, 3f, 1.8f) * (heavy ? 1.6f : 1f), Max = 0.18f, Range = heavy ? 5f : 3.5f });
        if (!blocked) flash[victim] = heavy ? 0.1f : 0.07f;
        shake = MathF.Max(shake, blocked ? 0.04f : heavy ? 0.16f : 0.07f);
    }

    /// Footfall effect matched to the surface: dust, sand, snow puffs, mud flecks, or water splashes.
    public void OnFootfall(Vector3 p, float amount, Surface s)
    {
        switch (s)
        {
            case Surface.Water: OnSplash(p, amount); return;
            case Surface.Metal: case Surface.Tile: return;   // hard, clean floors: nothing kicked up
            case Surface.Sand: OnDust(p, amount * 1.3f, new Color(150, 135, 105, 255)); return;
            case Surface.Snow: OnDust(p, amount * 1.2f, new Color(200, 205, 215, 255)); return;
            case Surface.Mud: OnDust(p, amount * 0.6f, new Color(55, 40, 28, 255)); return;
            case Surface.Grass: OnDust(p, amount * 0.25f, new Color(60, 70, 50, 255)); return;
            case Surface.Dirt: OnDust(p, amount * 1.1f, new Color(95, 78, 60, 255)); return;
            case Surface.Gravel: OnDust(p, amount * 1.0f, new Color(85, 82, 78, 255)); return;
            case Surface.Wood: OnDust(p, amount * 0.4f, new Color(70, 62, 55, 255)); return;
            default: OnDust(p, amount * 0.6f, new Color(70, 66, 62, 255)); return;
        }
    }

    public void OnSplash(Vector3 p, float amount)
    {
        int n = (int)(14 * amount) + 4;
        for (int i = 0; i < n; i++)
        {
            float a = (float)rng.NextDouble() * MathF.PI * 2, sp = (0.6f + (float)rng.NextDouble() * 1.4f) * (0.6f + amount * 0.5f);
            particles.Add(new Particle
            {
                P = p + new Vector3(0, 0.03f, 0),
                V = new Vector3(MathF.Cos(a) * sp, 1.2f + (float)rng.NextDouble() * 2.2f * amount, MathF.Sin(a) * sp * 0.6f),
                Max = 0.35f + (float)rng.NextDouble() * 0.35f, Size = 0.04f + (float)rng.NextDouble() * 0.05f, Grav = 9f, Drag = 0.8f,
                C = new Color(170, 195, 230, 255), Add = true,
            });
        }
    }

    public void OnDust(Vector3 p, float amount, Color? color = null)
    {
        Color c = color ?? new Color(70, 66, 62, 255);
        int n = (int)(6 * amount) + 2;
        for (int i = 0; i < n; i++)
        {
            particles.Add(new Particle
            {
                P = p + new Vector3(((float)rng.NextDouble() - 0.5f) * 0.4f, 0.05f, ((float)rng.NextDouble() - 0.5f) * 0.4f),
                V = new Vector3(((float)rng.NextDouble() - 0.5f) * 1.6f * amount, 0.3f + (float)rng.NextDouble() * 0.5f, ((float)rng.NextDouble() - 0.5f) * 0.8f),
                Max = 0.45f + (float)rng.NextDouble() * 0.35f, Size = 0.16f + 0.14f * amount, Grav = -0.2f, Drag = 2.5f,
                C = c, Add = false,
            });
        }
    }

    public void OnKO() { zoomPunch = 1f; shake = 0.3f; }

    // ---- weather (driven by the background sound choice) ----
    public enum WeatherKind { None, Rain, Snow }
    public WeatherKind Weather = WeatherKind.None;
    float lightning;
    readonly Vector3[] drops = new Vector3[700];
    bool dropsSeeded;

    public void Lightning() => lightning = 1f;

    void UpdateWeather(float dt)
    {
        lightning = MathF.Max(0, lightning - dt * 2.5f);
        if (Weather == WeatherKind.None) return;
        if (!dropsSeeded)
        {
            for (int i = 0; i < drops.Length; i++) drops[i] = RandomDrop(true);
            dropsSeeded = true;
        }
        float fall = Weather == WeatherKind.Rain ? 14f : 1.1f;
        for (int i = 0; i < drops.Length; i++)
        {
            var d = drops[i];
            d.Y -= fall * dt;
            if (Weather == WeatherKind.Snow) d.X += MathF.Sin(time * 0.8f + i) * 0.4f * dt + 0.25f * dt;
            else d.X += 1.2f * dt;   // slanted rain
            if (d.Y < 0)
            {
                if (Weather == WeatherKind.Rain && rng.NextDouble() < 0.15 && MathF.Abs(d.Z) < 3)
                    particles.Add(new Particle { P = new Vector3(d.X, 0.02f, d.Z), V = new Vector3(0, 0.6f, 0), Max = 0.12f, Size = 0.08f, C = new Color(160, 180, 210, 255), Add = true });
                d = RandomDrop(false);
            }
            drops[i] = d;
        }
    }

    Vector3 RandomDrop(bool anyHeight) => new(
        Cam.Position.X - 9 + (float)rng.NextDouble() * 18,
        anyHeight ? (float)rng.NextDouble() * 7f : 6f + (float)rng.NextDouble() * 1.5f,
        -6f + (float)rng.NextDouble() * 10f);

    void DrawWeather()
    {
        if (Weather == WeatherKind.None) return;
        Rlgl.DrawRenderBatchActive();
        Rlgl.DisableDepthMask();
        BeginBlendMode(BlendMode.Alpha);
        if (Weather == WeatherKind.Rain)
        {
            var slant = new Vector3(-0.03f, 0.38f, 0);
            foreach (var d in drops) DrawLine3D(d, d + slant, new Color(170, 185, 210, 110));
        }
        else
        {
            foreach (var d in drops) DrawBillboard(Cam, texGlow, d, 0.07f, new Color(235, 240, 255, 220));
        }
        EndBlendMode();
        Rlgl.DrawRenderBatchActive();
        Rlgl.EnableDepthMask();
    }

    public void Announce(string big, float seconds, Color c, string sub = "")
    {
        bigText = big; bigTime = 0; bigDur = seconds; bigColor = c; subText = sub; subTime = 0;
    }

    public void ResetHud()
    {
        for (int i = 0; i < 2; i++) { shownHealth[i] = trailHealth[i] = Sim.MaxHealth; comboShow[i] = 0; flash[i] = 0; }
    }

    public void ShowCombo(int attacker, int hits)
    {
        if (hits >= 2) { comboCount[attacker] = hits; comboShow[attacker] = 1.4f; }
    }

    // =====================================================================
    // Frame update
    // =====================================================================
    public void Update(in MatchState s, float dt, bool title)
    {
        time += dt;
        float x0 = s.P0.X / 1000f, x1 = s.P1.X / 1000f;
        float mid = (x0 + x1) / 2f, sep = MathF.Abs(x1 - x0);
        float targetZ = Math.Clamp(4.6f + sep * 0.62f, 6.4f, 10.5f);
        if (title) targetZ += 1.2f;
        float k = 1 - MathF.Exp(-dt * 6f);
        camX += (Math.Clamp(mid, -4.2f, 4.2f) - camX) * k;
        camZ += (targetZ - zoomPunch * 1.8f - camZ) * k;
        float maxY = MathF.Max(s.P0.Y, s.P1.Y) / 1000f;
        camY += (1.55f + maxY * 0.35f - camY) * k;
        zoomPunch = MathF.Max(0, zoomPunch - dt * 0.6f);

        shake = MathF.Max(0, shake - dt * 0.9f);
        var sh = new Vector3(((float)rng.NextDouble() - 0.5f), ((float)rng.NextDouble() - 0.5f), 0) * shake;
        float sway = title ? MathF.Sin(time * 0.15f) * 0.6f : 0;

        Cam.Position = new Vector3(camX + sway + sh.X, camY + sh.Y, camZ);
        Cam.Target = new Vector3(camX + sh.X * 0.5f, 1.05f + maxY * 0.3f + sh.Y * 0.5f, 0);
        Cam.Up = Vector3.UnitY;
        Cam.FovY = 32;
        Cam.Projection = CameraProjection.Perspective;
        AudioEngine.ListenerX = camX;

        // poses
        float pk = 1 - MathF.Exp(-dt * 28f);
        poses[0] = Pose.Lerp(poses[0], TargetPose(s.P0, 0), pk);
        poses[1] = Pose.Lerp(poses[1], TargetPose(s.P1, 1), pk);
        for (int i = 0; i < 2; i++)
        {
            flash[i] = MathF.Max(0, flash[i] - dt);
            comboShow[i] = MathF.Max(0, comboShow[i] - dt);
            float hp = i == 0 ? s.P0.Health : s.P1.Health;
            if (hp < shownHealth[i]) { shownHealth[i] = hp; trailDelay[i] = 0.45f; }
            else shownHealth[i] = hp;
            trailDelay[i] -= dt;
            if (trailDelay[i] <= 0 && trailHealth[i] > shownHealth[i]) trailHealth[i] = MathF.Max(shownHealth[i], trailHealth[i] - dt * 520);
            if (trailHealth[i] < shownHealth[i]) trailHealth[i] = shownHealth[i];
        }

        // particles
        for (int i = particles.Count - 1; i >= 0; i--)
        {
            var p = particles[i];
            p.Life += dt;
            if (p.Life >= p.Max) { particles.RemoveAt(i); continue; }
            p.V.Y -= p.Grav * dt;
            p.V *= MathF.Max(0, 1 - p.Drag * dt);
            p.P += p.V * dt;
            if (p.P.Y < 0.02f && p.Grav > 0) { p.P.Y = 0.02f; p.V.Y *= -0.3f; }
            particles[i] = p;
        }
        for (int i = flashLights.Count - 1; i >= 0; i--)
        {
            var f = flashLights[i]; f.Life += dt;
            if (f.Life >= f.Max) flashLights.RemoveAt(i); else flashLights[i] = f;
        }

        // embers from braziers
        UpdateWeather(dt);
        emberTimer -= dt;
        while (emberTimer < 0)
        {
            emberTimer += 0.06f;
            var b = BrazierPos[rng.Next(2)];
            particles.Add(new Particle
            {
                P = b + new Vector3(((float)rng.NextDouble() - 0.5f) * 0.4f, 1.1f, ((float)rng.NextDouble() - 0.5f) * 0.4f),
                V = new Vector3(((float)rng.NextDouble() - 0.5f) * 0.4f, 0.8f + (float)rng.NextDouble() * 1.2f, ((float)rng.NextDouble() - 0.5f) * 0.3f),
                Max = 1.2f + (float)rng.NextDouble() * 1.6f, Size = 0.025f + (float)rng.NextDouble() * 0.03f, Grav = -0.3f, Drag = 0.4f,
                C = new Color(255, 150, 60, 255), Add = true,
            });
        }

        bigTime += dt; subTime += dt;
    }

    // =====================================================================
    // Poses (purely visual; derived from simulation state)
    // =====================================================================
    Pose TargetPose(in Fighter f, int idx)
    {
        Pose p = Pose.Stance;
        float t = time + idx * 1.7f;
        float sf = f.StateFrame;
        static float Ramp(float x, float a, float b) => Math.Clamp((x - a) / (b - a), 0, 1);
        static float Ease(float x) => x * x * (3 - 2 * x);

        switch (f.State)
        {
            case FState.Idle when (f.PrevInput & Btn.Block) != 0:
                // holding the guard button
                p.NS = 1.4f; p.NE = 2.2f; p.FS = 1.25f; p.FE = 2.3f; p.Lean = 0.14f; p.HeadTilt = 0.2f;
                p.NH = 0.45f; p.NK = 0.85f; p.FH = -0.25f; p.FK = 0.75f;
                break;
            case FState.Idle:
                p.Lean += 0.025f * MathF.Sin(t * 2.4f);
                p.NE += 0.06f * MathF.Sin(t * 2.4f + 0.5f);
                p.FE += 0.05f * MathF.Sin(t * 2.4f + 1.1f);
                p.NK += 0.05f * MathF.Sin(t * 2.4f);
                p.FK += 0.05f * MathF.Sin(t * 2.4f);
                break;
            case FState.Walk:
            {
                float phase = f.X / 1000f / 1.12f * MathF.PI * 2 * f.Facing;
                float s = MathF.Sin(phase), c = MathF.Cos(phase);
                p.NH = 0.3f + 0.34f * s; p.FH = -0.22f - 0.34f * s;
                p.NK = 0.35f + 0.55f * MathF.Max(0, c); p.FK = 0.3f + 0.55f * MathF.Max(0, -c);
                p.Lean = 0.1f;
                break;
            }
            case FState.Crouch when (f.PrevInput & Btn.Block) != 0:
            case FState.Blockstun when f.CrouchBlock:
                // crouching guard
                p.NH = 1.35f; p.NK = 2.35f; p.FH = 0.55f; p.FK = 2.1f; p.Lean = 0.38f;
                p.NS = 1.5f; p.NE = 2.3f; p.FS = 1.35f; p.FE = 2.4f; p.HeadTilt = 0.25f;
                break;
            case FState.Crouch:
                p.NH = 1.35f; p.NK = 2.35f; p.FH = 0.55f; p.FK = 2.1f; p.Lean = 0.3f;
                p.NS = 0.95f; p.NE = 1.9f; p.FS = 0.7f; p.FE = 2.1f;
                p.Lean += 0.02f * MathF.Sin(t * 2.4f);
                break;
            case FState.JumpSquat:
            case FState.Land:
                p.NH = 0.85f; p.NK = 1.55f; p.FH = 0.05f; p.FK = 1.25f; p.Lean = 0.25f;
                break;
            case FState.Air:
                if (f.VY > 0) { p.NH = 1.25f; p.NK = 2.1f; p.FH = 0.75f; p.FK = 2.0f; }
                else { p.NH = 0.7f; p.NK = 1.0f; p.FH = 0.1f; p.FK = 0.7f; }
                p.Lean = 0.12f;
                break;
            case FState.Attack:
                switch (f.Attack)
                {
                    case AttackId.FrontPunch:   // jab with the lead hand
                    {
                        float ext = sf < 4 ? Ease(sf / 4f) : sf < 7 ? 1 : 1 - Ease(Ramp(sf, 7, 16));
                        p.NS = Lerp(0.85f, 1.57f, ext); p.NE = Lerp(1.75f, 0.05f, ext);
                        p.Lean = 0.08f + 0.12f * ext; p.Shift = 0.06f * ext;
                        p.FS = 0.45f; p.FE = 2.1f;
                        break;
                    }
                    case AttackId.BackPunch:    // cross with the rear hand
                    {
                        float wind = Ramp(sf, 0, 5) * (1 - Ramp(sf, 6, 10));
                        float ext = sf < 6 ? 0 : sf < 10 ? Ease(Ramp(sf, 6, 10)) : sf < 14 ? 1 : 1 - Ease(Ramp(sf, 14, 32));
                        p.FS = Lerp(0.55f, 1.55f, ext) - 0.35f * wind; p.FE = Lerp(2.0f, 0.0f, ext) + 0.2f * wind;
                        p.Lean = Lerp(0.08f, 0.42f, ext) - 0.12f * wind; p.Shift = 0.2f * ext;
                        p.NS = 0.5f; p.NE = 2.15f;
                        p.FH = Lerp(-0.32f, -0.6f, ext); p.FK = Lerp(0.35f, 0.1f, ext);
                        p.NH = Lerp(0.38f, 0.55f, ext); p.NK = Lerp(0.5f, 0.75f, ext);
                        break;
                    }
                    case AttackId.FrontKick:    // lead-leg push kick to the body
                    {
                        float chamber = Ramp(sf, 0, 3);
                        float ext = sf < 3 ? 0 : sf < 7 ? Ease(Ramp(sf, 3, 7)) : sf < 11 ? 1 : 1 - Ease(Ramp(sf, 11, 26));
                        float up = MathF.Max(chamber * (1 - Ramp(sf, 18, 26)), ext);
                        p.NH = Lerp(0.38f, 1.2f, up) + 0.25f * ext; p.NK = Lerp(0.5f, 2.0f, up * (1 - ext)) + 0.05f;
                        p.Lean = -0.3f * up; p.FH = -0.05f; p.FK = 0.15f;
                        p.NS = 0.6f; p.NE = 1.9f; p.FS = 0.25f; p.FE = 1.5f;
                        break;
                    }
                    case AttackId.BackKick:     // rear-leg roundhouse to the head
                    {
                        float chamber = Ramp(sf, 2, 8);
                        float ext = sf < 8 ? 0 : sf < 12 ? Ease(Ramp(sf, 8, 12)) : sf < 16 ? 1 : 1 - Ease(Ramp(sf, 16, 37));
                        float up = MathF.Max(chamber * (1 - Ramp(sf, 28, 37)), ext);
                        p.FH = Lerp(-0.32f, 1.35f, up) + 0.45f * ext; p.FK = Lerp(0.35f, 2.1f, up * (1 - ext)) + 0.05f;
                        p.Lean = -0.5f * up; p.Shift = 0.12f * ext;
                        p.NH = 0.05f; p.NK = 0.2f;
                        p.NS = 0.3f + 0.4f * up; p.NE = 1.4f; p.FS = 0.2f; p.FE = 1.2f;
                        break;
                    }
                    case AttackId.CrouchPunch:  // low jab from a crouch
                    {
                        float ext = sf < 4 ? Ease(sf / 4f) : sf < 7 ? 1 : 1 - Ease(Ramp(sf, 7, 15));
                        p.NH = 1.35f; p.NK = 2.35f; p.FH = 0.55f; p.FK = 2.1f; p.Lean = 0.35f + 0.1f * ext;
                        p.NS = Lerp(0.95f, 1.3f, ext); p.NE = Lerp(1.9f, 0.05f, ext); p.FS = 0.7f; p.FE = 2.1f;
                        p.Shift = 0.05f * ext;
                        break;
                    }
                    case AttackId.Uppercut:     // rising uppercut out of a crouch
                    {
                        float rise = Ease(Ramp(sf, 3, 12));
                        float back = 1 - Ease(Ramp(sf, 16, 38));
                        float k = rise * back;
                        p.NH = Lerp(1.35f, 0.3f, k); p.NK = Lerp(2.35f, 0.4f, k); p.FH = Lerp(0.55f, -0.2f, k); p.FK = Lerp(2.1f, 0.3f, k);
                        p.Lean = Lerp(0.4f, -0.2f, k);
                        p.FS = Lerp(0.6f, 2.75f, k); p.FE = Lerp(2.1f, 0.35f, k);
                        p.NS = 0.6f; p.NE = 2.0f; p.Shift = 0.08f * k;
                        break;
                    }
                    case AttackId.LowKick:      // quick kick to the shin from a crouch
                    {
                        float ext = sf < 5 ? Ease(sf / 5f) : sf < 8 ? 1 : 1 - Ease(Ramp(sf, 8, 19));
                        p.FH = 0.55f; p.FK = 2.1f; p.Lean = Lerp(0.3f, 0.05f, ext);
                        p.NH = Lerp(1.35f, 1.5f, ext); p.NK = Lerp(2.35f, 0.15f, ext);
                        p.NS = 0.95f; p.NE = 1.9f; p.FS = 0.7f; p.FE = 2.1f;
                        break;
                    }
                    case AttackId.Sweep:        // low spinning leg sweep along the floor
                    {
                        float ext = sf < 11 ? Ease(Ramp(sf, 3, 11)) : sf < 15 ? 1 : 1 - Ease(Ramp(sf, 15, 39));
                        p.NH = 1.4f; p.NK = 2.4f; p.Lean = Lerp(0.35f, 0.75f, ext);
                        p.FH = Lerp(0.55f, 1.55f, ext); p.FK = Lerp(2.1f, 0.05f, ext);
                        p.NS = 1.6f; p.NE = 0.6f; p.FS = 0.4f; p.FE = 1.2f;   // hand down for balance
                        p.Shift = -0.1f * ext;
                        break;
                    }
                    case AttackId.Overhead:     // leaping hammer fist that comes down on the head
                    {
                        float raise = Ease(Ramp(sf, 0, 14));
                        float smash = Ease(Ramp(sf, 15, 20));
                        float recover = Ease(Ramp(sf, 24, 38));
                        p.FS = Lerp(Lerp(0.55f, 3.0f, raise), 1.25f, smash); p.FE = Lerp(0.6f, 0.15f, smash);
                        p.FS = Lerp(p.FS, 0.55f, recover); p.FE = Lerp(p.FE, 2.0f, recover);
                        p.Lean = Lerp(Lerp(0.08f, -0.25f, raise), 0.5f, smash); p.Lean = Lerp(p.Lean, 0.08f, recover);
                        p.NS = 0.4f; p.NE = 1.8f; p.Shift = 0.18f * smash * (1 - recover);
                        p.NH = Lerp(0.38f, 0.7f, smash); p.NK = Lerp(0.5f, 1.0f, smash);
                        break;
                    }
                    case AttackId.AirKick:
                    {
                        float ext = Ease(Ramp(sf, 0, 4));
                        p.NH = Lerp(1.2f, 1.0f, ext); p.NK = Lerp(2.0f, 0.05f, ext);
                        p.FH = 0.5f; p.FK = 1.9f; p.Lean = -0.2f * ext;
                        break;
                    }
                }
                break;
            case FState.Hitstun:
            {
                float k = Math.Clamp(f.Stun / 14f, 0, 1);
                p.Lean = Lerp(0.08f, -0.3f, k); p.HeadTilt = -0.45f * k;
                p.NS = Lerp(0.85f, 0.35f, k); p.NE = Lerp(1.75f, 0.7f, k);
                p.FS = Lerp(0.55f, 0.2f, k); p.FE = Lerp(2.0f, 0.6f, k);
                p.NH = Lerp(0.38f, 0.55f, k); p.NK = Lerp(0.5f, 1.0f, k); p.FH = Lerp(-0.32f, -0.15f, k); p.FK = Lerp(0.35f, 0.8f, k);
                p.Shift = -0.1f * k;
                if (f.Y > 0) { p.NH = 0.7f; p.NK = 1.1f; p.FH = 0.3f; p.FK = 0.9f; }
                break;
            }
            case FState.Blockstun:
                p.NS = 1.45f; p.NE = 2.25f; p.FS = 1.3f; p.FE = 2.35f; p.Lean = 0.16f; p.HeadTilt = 0.25f;
                p.NH = 0.5f; p.NK = 0.95f; p.FH = -0.2f; p.FK = 0.85f; p.Shift = -0.04f;
                break;
            case FState.Knockdown:
            {
                // fall flat, lie there, then roll back up to standing
                float down = Ease(Math.Clamp(sf / 14f, 0, 1));
                float up = Ease(Math.Clamp((sf - (Sim.KnockdownFrames - 16)) / 16f, 0, 1));
                float fall = down * (1 - up);
                p.Fall = fall; p.Lean = -0.2f * fall; p.HeadTilt = -0.3f * fall;
                p.NS = Lerp(0.85f, 2.4f, fall); p.NE = 0.4f; p.FS = Lerp(0.55f, 2.2f, fall); p.FE = 0.5f;
                p.NH = Lerp(0.38f, 0.5f, fall); p.NK = Lerp(0.5f, 0.9f, fall); p.FH = 0.1f; p.FK = 0.7f;
                break;
            }
            case FState.KO:
            {
                float fall = Ease(Math.Clamp(sf / 28f, 0, 1));
                p.Fall = fall; p.Lean = -0.2f * fall; p.HeadTilt = -0.4f;
                p.NS = Lerp(0.3f, 2.7f, fall); p.NE = 0.3f; p.FS = Lerp(0.2f, 2.4f, fall); p.FE = 0.5f;
                p.NH = 0.25f; p.NK = 0.35f; p.FH = 0.05f; p.FK = 0.6f;
                break;
            }
            case FState.Win:
            {
                float up = Ease(Math.Clamp(sf / 20f, 0, 1));
                p.FS = Lerp(0.55f, 2.95f, up); p.FE = Lerp(2.0f, 0.25f, up);
                p.NS = 0.35f; p.NE = 1.7f; p.Lean = -0.05f;
                p.NH = 0.2f; p.NK = 0.2f; p.FH = -0.15f; p.FK = 0.15f;
                p.HeadTilt = 0.15f * MathF.Sin(t * 2);
                break;
            }
        }
        return p;
    }

    static float Lerp(float a, float b, float t) => a + (b - a) * t;

    // =====================================================================
    // Drawing
    // =====================================================================
    public void Draw(in MatchState s, Look[] looks, bool title)
    {
        int sw = GetScreenWidth(), shh = GetScreenHeight();
        DrawSky(sw, shh);

        // lights
        var pos = new Vector3[6]; var col = new Vector3[6]; var rng6 = new float[6];
        int n = 0;
        for (int i = 0; i < 2; i++)
        {
            float fl = 0.85f + 0.1f * MathF.Sin(time * 13 + i * 3) + 0.06f * MathF.Sin(time * 23.7f + i);
            pos[n] = BrazierPos[i] + new Vector3(0, 1.4f, 0.2f); col[n] = new Vector3(3.2f, 1.55f, 0.55f) * fl; rng6[n] = 10f; n++;
        }
        for (int i = 0; i < 2; i++) { pos[n] = LanternPos[i] + new Vector3(0, -0.2f, 0.5f); col[n] = new Vector3(1.6f, 0.9f, 0.4f); rng6[n] = 6f; n++; }
        foreach (var f in flashLights)
        {
            if (n >= 6) break;
            float a = 1 - f.Life / f.Max;
            pos[n] = f.P; col[n] = f.C * a * a; rng6[n] = f.Range; n++;
        }
        SetShaderValue(lit, locPointCount, n, ShaderUniformDataType.Int);
        SetShaderValueV(lit, locPointPos, pos, ShaderUniformDataType.Vec3, 6);
        SetShaderValueV(lit, locPointColor, col, ShaderUniformDataType.Vec3, 6);
        SetShaderValueV(lit, locPointRange, rng6, ShaderUniformDataType.Float, 6);
        SetShaderValue(lit, locViewPos, Cam.Position, ShaderUniformDataType.Vec3);
        // lightning brightens the moonlight for a moment
        float bolt = lightning > 0 ? lightning * lightning : 0;
        SetShaderValue(lit, locSunColor, new Vector3(0.50f, 0.58f, 0.85f) + new Vector3(2.2f, 2.3f, 2.6f) * bolt, ShaderUniformDataType.Vec3);

        BeginMode3D(Cam);
        DrawStage();
        DrawFighter(s.P0, poses[0], looks[0], flash[0]);
        DrawFighter(s.P1, poses[1], looks[1], flash[1]);
        DrawTransparent(s);
        DrawWeather();
        EndMode3D();

        DrawVignette(sw, shh);
        if (lightning > 0) DrawRectangle(0, 0, sw, shh, new Color(220, 230, 255, (int)(90 * lightning * lightning)));
    }

    void DrawSky(int w, int h)
    {
        Color top = new(4, 5, 14, 255);
        Color horizon = ToneMap(FogLinear);
        DrawRectangleGradientV(0, 0, w, h, top, horizon);
        for (int i = 0; i < stars.Length; i++)
        {
            float tw = 0.6f + 0.4f * MathF.Sin(time * (1.5f + i % 5) + starPhase[i]);
            byte a = (byte)(tw * (120 + (i * 37) % 135));
            float sx = stars[i].X * w - camX * 4, sy = stars[i].Y * h;
            sx = ((sx % w) + w) % w;
            DrawCircleV(new Vector2(sx, sy), i % 7 == 0 ? 1.6f : 1.0f, new Color((byte)220, (byte)230, (byte)255, a));
        }
    }

    public static Color ToneMap(Vector3 c)
    {
        Vector3 Aces(Vector3 x) => (x * (2.51f * x + new Vector3(0.03f))) / (x * (2.43f * x + new Vector3(0.59f)) + new Vector3(0.14f));
        var t = Aces(c);
        static byte G(float v) => (byte)Math.Clamp(MathF.Pow(Math.Clamp(v, 0, 1), 1 / 2.2f) * 255, 0, 255);
        return new Color(G(t.X), G(t.Y), G(t.Z), (byte)255);
    }

    void DrawVignette(int w, int h)
    {
        int band = h / 5;
        DrawRectangleGradientV(0, 0, w, band, new Color(0, 0, 0, 120), new Color(0, 0, 0, 0));
        DrawRectangleGradientV(0, h - band, w, band, new Color(0, 0, 0, 0), new Color(0, 0, 0, 140));
        DrawRectangleGradientH(0, 0, w / 6, h, new Color(0, 0, 0, 110), new Color(0, 0, 0, 0));
        DrawRectangleGradientH(w - w / 6, 0, w / 6, h, new Color(0, 0, 0, 0), new Color(0, 0, 0, 110));
    }

    // ---- primitives ----
    static Matrix4x4 AlignY(Vector3 dir)
    {
        float d = Vector3.Dot(Vector3.UnitY, dir);
        if (d > 0.99999f) return Raymath.MatrixIdentity();
        if (d < -0.99999f) return Raymath.MatrixRotate(Vector3.UnitX, MathF.PI);
        var axis = Vector3.Normalize(Vector3.Cross(Vector3.UnitY, dir));
        return Raymath.MatrixRotate(axis, MathF.Acos(d));
    }

    static Matrix4x4 TRS(Vector3 t, Matrix4x4 r, Vector3 s)
        => Raymath.MatrixMultiply(Raymath.MatrixMultiply(Raymath.MatrixScale(s.X, s.Y, s.Z), r), Raymath.MatrixTranslate(t.X, t.Y, t.Z));

    static void DrawM(Model m, Matrix4x4 xf, Color c)
    {
        m.Transform = xf;
        DrawModel(m, Vector3.Zero, 1f, c);
    }

    void Segment(Vector3 a, Vector3 b, float r, Color c, bool caps = true)
    {
        var d = b - a; float len = d.Length();
        if (len < 1e-4f) return;
        DrawM(mCyl, TRS(a, AlignY(d / len), new Vector3(r, len, r)), c);
        if (caps) { Ball(a, r, c); Ball(b, r, c); }
    }

    void Ball(Vector3 p, float r, Color c) => DrawM(mSphere, TRS(p, Raymath.MatrixIdentity(), new Vector3(r)), c);
    void Ellipsoid(Vector3 p, Vector3 dir, Vector3 s, Color c) => DrawM(mSphere, TRS(p, AlignY(Vector3.Normalize(dir)), s), c);
    void Box(Vector3 p, Vector3 s, Color c) => DrawM(mCube, TRS(p, Raymath.MatrixIdentity(), s), c);
    void Cyl(Vector3 basePos, float r, float h, Color c) => DrawM(mCyl, TRS(basePos, Raymath.MatrixIdentity(), new Vector3(r, h, r)), c);
    void Cone(Vector3 basePos, float r, float h, Color c) => DrawM(mCone, TRS(basePos, Raymath.MatrixIdentity(), new Vector3(r, h, r)), c);

    void Emissive(Vector3 e) => SetShaderValue(lit, locEmissive, e, ShaderUniformDataType.Vec3);

    // ---- stage ----
    void DrawStage()
    {
        // floor: one strip per surface, straight from the stage layout (or a single surface in training)
        float zc = (FloorZ0 + FloorZ1) / 2f, depth = FloorZ1 - FloorZ0;
        bool first = true;
        foreach (var z in Stage.Zones(-32f, 32f))
        {
            var m = surf[(int)z.S];
            float w = z.X1 - z.X0;
            Tile(w / m.TileSize, depth / m.TileSize);
            Spec(m.SpecPow, m.SpecStr);
            float y = z.S == Surface.Water || z.S == Surface.Mud ? -0.004f : 0f;
            DrawModelEx(m.Model, new Vector3((z.X0 + z.X1) / 2f, y, zc), Vector3.UnitY, 0, new Vector3(w, 1, depth), m.Tint);
            // a stone kerb (or iron frame next to the grate) marks each change of surface
            if (!first)
            {
                Tile(1, 1);
                bool iron = z.S == Surface.Metal;
                Spec(iron ? 60 : 20, iron ? 0.8f : 0.2f);
                Box(new Vector3(z.X0, 0.018f, zc), new Vector3(0.1f, 0.04f, depth), iron ? new Color(45, 45, 50, 255) : new Color(105, 100, 96, 255));
            }
            first = false;
        }
        Tile(1, 1);
        Spec(20, 0.2f);
        // grass tufts on grass, pebbles on gravel and dirt (kept off the fighting line)
        foreach (var t in tufts)
            if (Stage.SurfaceAt((int)(t.pos.X * 1000)) == Surface.Grass) Cone(t.pos, t.r, t.h, new Color(40, 70, 36, 255));
        foreach (var p in pebbles)
        {
            var s = Stage.SurfaceAt((int)(p.pos.X * 1000));
            if (s == Surface.Gravel || (s == Surface.Dirt && p.s.X < 0.06f)) Ellipsoid(p.pos, Vector3.UnitY, p.s, new Color(110, 106, 100, 255));
        }
        Spec(12, 0.08f);

        // back wall + roof cap
        var stoneMat = mCube;
        stoneMat.Materials[0].Maps[(int)MaterialMapIndex.Albedo].Texture = texStone;
        Tile(17.5f, 1.1f);
        DrawM(stoneMat, TRS(new Vector3(0, 2.25f, -11f), Raymath.MatrixIdentity(), new Vector3(70, 4.5f, 1f)), new Color(120, 112, 108, 255));
        Tile(1, 1);
        mCube.Materials[0].Maps[(int)MaterialMapIndex.Albedo].Texture = texWhite;
        Box(new Vector3(0, 4.62f, -10.9f), new Vector3(70.6f, 0.28f, 1.7f), new Color(38, 34, 44, 255));
        Box(new Vector3(0, 4.85f, -11.1f), new Vector3(70f, 0.2f, 1.2f), new Color(30, 27, 36, 255));

        // gate
        Spec(48, 0.55f);
        Color lacquer = new(135, 26, 22, 255), lacquerDark = new(70, 14, 14, 255);
        foreach (float gx in new[] { -3.3f, 3.3f })
        {
            Cyl(new Vector3(gx, 0, -9.6f), 0.38f, 6.2f, lacquer);
            Box(new Vector3(gx, 0.3f, -9.6f), new Vector3(1.0f, 0.6f, 1.0f), new Color(70, 66, 64, 255));
        }
        Box(new Vector3(0, 6.25f, -9.6f), new Vector3(10.2f, 0.5f, 0.8f), lacquerDark);
        Box(new Vector3(0, 6.6f, -9.6f), new Vector3(11f, 0.22f, 1.0f), new Color(25, 22, 28, 255));
        Box(new Vector3(0, 5.2f, -9.6f), new Vector3(7.6f, 0.32f, 0.5f), lacquer);
        Box(new Vector3(0, 5.75f, -9.55f), new Vector3(0.9f, 0.8f, 0.3f), lacquerDark);

        // colonnade
        foreach (float px in new[] { -18f, -14f, -10f, 10f, 14f, 18f })
        {
            Cyl(new Vector3(px, 0, -8.6f), 0.26f, 4.1f, lacquer);
            Box(new Vector3(px, 0.18f, -8.6f), new Vector3(0.7f, 0.36f, 0.7f), new Color(80, 76, 72, 255));
        }
        Box(new Vector3(-14f, 4.15f, -8.6f), new Vector3(9.2f, 0.32f, 0.5f), lacquerDark);
        Box(new Vector3(14f, 4.15f, -8.6f), new Vector3(9.2f, 0.32f, 0.5f), lacquerDark);
        Spec(12, 0.08f);

        // trees peeking over the wall
        foreach (var t in trees)
        {
            Cyl(t.pos, 0.18f, t.h * 0.4f, new Color(40, 30, 26, 255));
            for (int k = 0; k < 3; k++)
                Cone(t.pos + new Vector3(0, t.h * (0.3f + k * 0.2f), 0), t.r * (1 - k * 0.25f), t.h * 0.4f, new Color(22, 40, 34, 255));
        }

        // mountains far away (fog does the rest)
        foreach (var m in mountains) DrawM(mCone, TRS(m.pos, Raymath.MatrixIdentity(), m.scale), m.c);

        // braziers
        foreach (var b in BrazierPos)
        {
            Cyl(b, 0.24f, 0.9f, new Color(95, 90, 86, 255));
            Box(b + new Vector3(0, 0.05f, 0), new Vector3(0.7f, 0.1f, 0.7f), new Color(80, 76, 72, 255));
            Spec(30, 0.5f);
            Ellipsoid(b + new Vector3(0, 0.98f, 0), Vector3.UnitY, new Vector3(0.45f, 0.18f, 0.45f), new Color(48, 42, 40, 255));
            Spec(12, 0.08f);
            Emissive(new Vector3(1.6f, 0.5f, 0.1f));
            Ellipsoid(b + new Vector3(0, 1.08f, 0), Vector3.UnitY, new Vector3(0.36f, 0.06f, 0.36f), new Color(255, 120, 40, 255));
            Emissive(Vector3.Zero);
        }

        // paper lanterns
        foreach (var l in LanternPos)
        {
            Emissive(new Vector3(1.3f, 0.7f, 0.3f));
            Ellipsoid(l, Vector3.UnitY, new Vector3(0.24f, 0.32f, 0.24f), new Color(255, 200, 140, 255));
            Emissive(Vector3.Zero);
            Box(l + new Vector3(0, 0.36f, 0), new Vector3(0.16f, 0.06f, 0.16f), new Color(30, 26, 26, 255));
            Box(l + new Vector3(0, 0.6f, 0), new Vector3(0.02f, 0.45f, 0.02f), new Color(30, 26, 26, 255));
        }

        // moon (not fogged)
        SetShaderValue(lit, locFogDensity, 0f, ShaderUniformDataType.Float);
        Emissive(new Vector3(1.1f, 1.15f, 1.3f));
        Ball(new Vector3(-38, 40, -150), 6f, new Color(200, 205, 220, 255));
        Emissive(Vector3.Zero);
        SetShaderValue(lit, locFogDensity, 0.017f, ShaderUniformDataType.Float);
    }

    // ---- fighter ----
    void DrawFighter(in Fighter f, Pose p, Look look, float flashT)
    {
        float fac = f.Facing;
        bool grounded = f.Y == 0 && f.State != FState.Air && !(f.State == FState.Attack && f.Attack == AttackId.AirKick);
        float bx = f.X / 1000f, by = f.Y / 1000f;

        // local 2D skeleton (u = forward, v = up)
        static Vector2 Dir(float a) => new(MathF.Sin(a), -MathF.Cos(a));
        var hip = new Vector2(0, 0.95f);
        var tDir = new Vector2(MathF.Sin(p.Lean), MathF.Cos(p.Lean));
        var chest = hip + tDir * 0.30f;
        var neck = hip + tDir * 0.52f;
        float ht = p.Lean + p.HeadTilt;
        var head = neck + new Vector2(MathF.Sin(ht), MathF.Cos(ht)) * 0.16f;
        var shoulder = neck - tDir * 0.05f;
        var elN = shoulder + Dir(p.NS + p.Lean) * 0.29f; var haN = elN + Dir(p.NS + p.Lean + p.NE) * 0.27f;
        var elF = shoulder + Dir(p.FS + p.Lean) * 0.29f; var haF = elF + Dir(p.FS + p.Lean + p.FE) * 0.27f;
        var knN = hip + Dir(p.NH) * 0.45f; var ftN = knN + Dir(p.NH - p.NK) * 0.44f;
        var knF = hip + Dir(p.FH) * 0.45f; var ftF = knF + Dir(p.FH - p.FK) * 0.44f;

        Vector2[] pts = { hip, chest, neck, head, shoulder, elN, haN, elF, haF, knN, ftN, knF, ftF };
        // falling backwards (KO)
        if (p.Fall > 0)
        {
            float th = p.Fall * MathF.PI / 2 * 0.96f;
            float c = MathF.Cos(th), s = MathF.Sin(th);
            for (int i = 0; i < pts.Length; i++) pts[i] = new Vector2(pts[i].X * c - pts[i].Y * s, pts[i].X * s + pts[i].Y * c);
        }
        float lift;
        if (grounded || f.State == FState.KO && f.Y == 0)
        {
            float minV = float.MaxValue;
            foreach (var q in pts) minV = MathF.Min(minV, q.Y);
            lift = -minV + 0.06f + p.Fall * 0.08f;
        }
        else lift = 0.06f;

        Vector3 W(Vector2 q, float z) => new(bx + fac * (q.X + p.Shift), by + q.Y + lift, z);
        hip = pts[0]; chest = pts[1]; neck = pts[2]; head = pts[3]; shoulder = pts[4];
        elN = pts[5]; haN = pts[6]; elF = pts[7]; haF = pts[8]; knN = pts[9]; ftN = pts[10]; knF = pts[11]; ftF = pts[12];
        var up3 = Vector3.Normalize(W(neck, 0) - W(hip, 0));
        var fwd3 = new Vector3(fac, 0, 0);
        var side = Vector3.Normalize(Vector3.Cross(fwd3, up3)); // points toward camera for fac>0; fix below
        if (side.Z < 0) side = -side;

        Emissive(new Vector3(1f, 0.85f, 0.7f) * MathF.Min(1, flashT * 12) * 0.45f);

        // legs (far first)
        Spec(10, 0.06f);
        Vector3 hipF = W(hip, -0.11f), hipN = W(hip, 0.11f);
        Segment(hipF, W(knF, -0.12f), 0.088f, look.GiDark); Segment(W(knF, -0.12f), W(ftF, -0.12f), 0.072f, look.GiDark);
        Segment(hipN, W(knN, 0.12f), 0.09f, look.Gi); Segment(W(knN, 0.12f), W(ftN, 0.12f), 0.074f, look.Gi);
        Spec(20, 0.2f);
        Box(W(ftF, -0.12f) + new Vector3(fac * 0.06f, -0.025f, 0), new Vector3(0.25f, 0.08f, 0.11f), look.Feet);
        Box(W(ftN, 0.12f) + new Vector3(fac * 0.06f, -0.025f, 0), new Vector3(0.25f, 0.08f, 0.11f), look.Feet);

        // torso
        Spec(10, 0.06f);
        Ellipsoid(W(hip, 0) + up3 * 0.04f, up3, new Vector3(0.18f, 0.15f, 0.17f), look.Gi);
        Segment(W(hip, 0) + up3 * 0.05f, W(chest, 0), 0.155f, look.Gi);
        Ellipsoid(W(chest, 0) + up3 * 0.04f, up3, new Vector3(0.2f, 0.25f, 0.21f), look.Gi);
        // collar / lapel hint
        Ellipsoid(W(neck, 0) - up3 * 0.07f + fwd3 * 0.1f, up3, new Vector3(0.07f, 0.1f, 0.06f), look.Skin);
        // belt
        var beltBase = W(hip, 0) + up3 * 0.1f;
        Segment(beltBase, beltBase + up3 * 0.055f, 0.168f, look.Accent, false);
        Segment(beltBase + fwd3 * 0.15f + up3 * 0.02f, beltBase + fwd3 * 0.19f - up3 * 0.16f + side * 0.04f, 0.018f, look.Accent);
        Segment(beltBase + fwd3 * 0.15f + up3 * 0.02f, beltBase + fwd3 * 0.17f - up3 * 0.14f - side * 0.04f, 0.018f, look.Accent);

        // neck + head
        Spec(24, 0.2f);
        Segment(W(neck, 0), W(head, 0), 0.055f, look.Skin);
        var hc = W(head, 0);
        var headUp = Vector3.Normalize(hc - W(neck, 0));
        var headFwd = Vector3.Normalize(fwd3 - headUp * Vector3.Dot(fwd3, headUp));
        Ball(hc, 0.115f, look.Skin);
        Spec(30, 0.3f);
        Ellipsoid(hc + headUp * 0.035f - headFwd * 0.03f, headUp, new Vector3(0.122f, 0.105f, 0.122f), look.Hair);
        // headband with trailing tails
        var bandC = hc + headUp * 0.065f - headFwd * 0.005f;
        Segment(bandC - headUp * 0.02f, bandC + headUp * 0.018f, 0.121f, look.Band, false);
        float wave = MathF.Sin(time * 7 + bx) * 0.04f;
        var tailRoot = bandC - headFwd * 0.12f;
        Segment(tailRoot, tailRoot - headFwd * 0.18f - headUp * (0.06f + wave) + new Vector3(0, 0, 0.03f), 0.016f, look.Band);
        Segment(tailRoot, tailRoot - headFwd * 0.15f - headUp * (0.1f - wave) - new Vector3(0, 0, 0.03f), 0.014f, look.Band);
        // eyes
        Spec(60, 0.8f);
        Ball(hc + headFwd * 0.105f + headUp * 0.01f + new Vector3(0, 0, 0.042f), 0.014f, new Color(20, 18, 18, 255));
        Ball(hc + headFwd * 0.105f + headUp * 0.01f - new Vector3(0, 0, 0.042f), 0.014f, new Color(20, 18, 18, 255));

        // arms (far, then near)
        Spec(10, 0.06f);
        Vector3 shF = W(shoulder, -0.21f), shN = W(shoulder, 0.21f);
        Ball(shF, 0.075f, look.GiDark);
        Segment(shF, W(elF, -0.23f), 0.062f, look.GiDark);
        Spec(24, 0.2f);
        Segment(W(elF, -0.23f), W(haF, -0.22f), 0.048f, look.Skin);
        Ball(W(haF, -0.22f), 0.064f, look.Hands);
        Spec(10, 0.06f);
        Ball(shN, 0.078f, look.Gi);
        Segment(shN, W(elN, 0.23f), 0.064f, look.Gi);
        Spec(24, 0.2f);
        Segment(W(elN, 0.23f), W(haN, 0.22f), 0.05f, look.Skin);
        Ball(W(haN, 0.22f), 0.066f, look.Hands);

        Emissive(Vector3.Zero);
        Spec(16, 0.15f);
    }

    // ---- transparent pass: shadows, flames, glows, particles ----
    void DrawTransparent(in MatchState s)
    {
        Rlgl.DrawRenderBatchActive();
        Rlgl.DisableDepthMask();

        // blob shadows
        BeginBlendMode(BlendMode.Alpha);
        foreach (var f in new[] { s.P0, s.P1 })
        {
            float h = f.Y / 1000f;
            float a = Math.Clamp(1 - h * 0.6f, 0.25f, 1f);
            float lying = f.State == FState.KO || f.State == FState.Knockdown ? 1.7f : 1f;
            DrawModelEx(mShadow, new Vector3(f.X / 1000f - f.Facing * (lying - 1) * 0.6f, 0.012f, 0), Vector3.UnitY, 0, new Vector3(1.6f * lying, 1, 0.75f), new Color((byte)255, (byte)255, (byte)255, (byte)(a * 255)));
        }
        foreach (var b in BrazierPos)
            DrawModelEx(mShadow, b + new Vector3(0, 0.012f, 0), Vector3.UnitY, 0, new Vector3(1.2f, 1, 1.2f), new Color(255, 255, 255, 200));
        EndBlendMode();

        // dust (alpha)
        BeginBlendMode(BlendMode.Alpha);
        foreach (var p in particles)
        {
            if (p.Add) continue;
            float t = p.Life / p.Max;
            byte a = (byte)(MathF.Sin(t * MathF.PI) * 60);
            DrawBillboard(Cam, texGlow, p.P, p.Size * (1 + t), new Color(p.C.R, p.C.G, p.C.B, a));
        }
        EndBlendMode();

        BeginBlendMode(BlendMode.Additive);
        // brazier flames
        for (int i = 0; i < 2; i++)
        {
            var b = BrazierPos[i] + new Vector3(0, 1.1f, 0);
            DrawBillboard(Cam, texGlow, b + new Vector3(0, 0.3f, 0), 3.4f, new Color(255, 120, 40, 46));
            for (int k = 0; k < 6; k++)
            {
                float ph = time * (5 + k) + k * 1.3f + i * 2;
                float hgt = 0.12f + k * 0.09f + 0.05f * MathF.Sin(ph);
                float sz = (0.75f - k * 0.09f) * (0.9f + 0.15f * MathF.Sin(ph * 1.7f));
                var off = new Vector3(0.06f * MathF.Sin(ph * 0.9f), hgt, 0.05f * MathF.Cos(ph));
                Color c = k < 2 ? new Color(255, 200, 110, 150) : new Color(255, 150 - k * 15, 50, 140 - k * 12);
                DrawBillboard(Cam, texGlow, b + off, sz, c);
            }
        }
        // lantern glows
        foreach (var l in LanternPos) DrawBillboard(Cam, texGlow, l + new Vector3(0, 0, 0.3f), 1.6f, new Color(255, 170, 90, 70));
        // moon glow
        DrawBillboard(Cam, texGlow, new Vector3(-38, 40, -150), 60f, new Color(140, 160, 220, 60));
        // sparks & flashes
        foreach (var p in particles)
        {
            if (!p.Add) continue;
            float t = p.Life / p.Max;
            float fade = 1 - t;
            byte a = (byte)(255 * fade);
            DrawBillboard(Cam, texGlow, p.P, p.Size * (p.Size > 0.5f ? (0.6f + t) : 1.6f), new Color(p.C.R, p.C.G, p.C.B, a));
        }
        EndBlendMode();

        Rlgl.DrawRenderBatchActive();
        Rlgl.EnableDepthMask();
    }

    // =====================================================================
    // HUD / text
    // =====================================================================
    public float UiScale => GetScreenHeight() / 1080f;

    public void Text(string text, float x, float y, float size, Color c, float align = 0f, bool shadow = true)
    {
        float s = size * UiScale;
        var m = MeasureTextEx(Font, text, s, s * 0.02f);
        var p = new Vector2(x - m.X * align, y);
        if (shadow) DrawTextEx(Font, text, p + new Vector2(2, 3) * UiScale, s, s * 0.02f, new Color(0, 0, 0, (int)(c.A * 0.7f)));
        DrawTextEx(Font, text, p, s, s * 0.02f, c);
    }

    public void DrawHud(in MatchState s, Look[] looks, bool cpuP2)
    {
        int w = GetScreenWidth();
        float u = UiScale;
        float barW = w * 0.38f, barH = 34 * u, barY = 44 * u;
        for (int i = 0; i < 2; i++)
        {
            var f = i == 0 ? s.P0 : s.P1;
            float x = i == 0 ? w * 0.06f : w * 0.56f;
            DrawRectangleRounded(new Rectangle(x - 4 * u, barY - 4 * u, barW + 8 * u, barH + 8 * u), 0.3f, 6, new Color(0, 0, 0, 170));
            DrawRectangle((int)x, (int)barY, (int)barW, (int)barH, new Color(40, 12, 14, 255));
            float hp = shownHealth[i] / Sim.MaxHealth, tr = trailHealth[i] / Sim.MaxHealth;
            // anchored to the screen edge; drains toward the outside
            float trW = barW * tr, hpW = barW * hp;
            float trX = i == 0 ? x : x + barW - trW;
            float hpX = i == 0 ? x : x + barW - hpW;
            DrawRectangle((int)trX, (int)barY, (int)trW, (int)barH, new Color(230, 60, 40, 255));
            bool low = hp < 0.25f;
            float pulse = low ? 0.5f + 0.5f * MathF.Sin(time * 10) : 0;
            Color top = low ? new Color(255, (int)(90 + 80 * pulse), 60, 255) : new Color(255, 226, 90, 255);
            Color bot = low ? new Color(200, 40, 30, 255) : new Color(240, 140, 30, 255);
            DrawRectangleGradientV((int)hpX, (int)barY, (int)hpW, (int)barH, top, bot);
            DrawRectangle((int)hpX, (int)barY, (int)hpW, (int)(barH * 0.28f), new Color(255, 255, 255, 50));
            DrawRectangleLinesEx(new Rectangle(x, barY, barW, barH), 2 * u, new Color(255, 255, 255, 90));

            string name = looks[i].Name + (i == 1 && cpuP2 ? "  (CPU)" : "");
            Text(name, i == 0 ? x : x + barW, barY + barH + 8 * u, 34, Color.White, i == 0 ? 0 : 1);
            // round win pips
            for (int k = 0; k < Sim.WinsNeeded; k++)
            {
                float px = i == 0 ? x + barW - 14 * u - k * 30 * u : x + 14 * u + k * 30 * u;
                var c = new Vector2(px, barY + barH + 26 * u);
                DrawCircleV(c, 10 * u, new Color(0, 0, 0, 160));
                DrawCircleV(c, 7.5f * u, f.Wins > k ? new Color(255, 200, 60, 255) : new Color(70, 70, 80, 255));
            }
            // combo
            if (comboShow[i] > 0)
            {
                float a = Math.Clamp(comboShow[i] / 0.4f, 0, 1);
                Color cc = new Color(255, 230, 120, (int)(255 * a));
                float cx = i == 0 ? w * 0.08f : w * 0.92f;
                Text($"{comboCount[i]} HITS", cx, 210 * u, 64, cc, i == 0 ? 0 : 1);
                Text("COMBO", cx, 280 * u, 30, new Color(255, 255, 255, (int)(200 * a)), i == 0 ? 0 : 1);
            }
        }

        // timer (or training banner)
        float tx = w / 2f;
        DrawRectangleRounded(new Rectangle(tx - 52 * u, 26 * u, 104 * u, 78 * u), 0.25f, 6, new Color(0, 0, 0, 170));
        if (training)
        {
            Text("--", tx, 26 * u, 72, Color.White, 0.5f);
            Text("TRAINING", tx, 108 * u, 24, new Color(120, 220, 255, 230), 0.5f);
            if (!string.IsNullOrEmpty(trainingInfo))
                Text(trainingInfo, tx, GetScreenHeight() - 70 * u, 28, new Color(230, 230, 240, 220), 0.5f);
        }
        else
        {
            int secs = (s.Timer + Sim.FPS - 1) / Sim.FPS;
            Text(secs.ToString("00"), tx, 26 * u, 72, secs <= 10 && s.Phase == Phase.Fight ? new Color(255, 120, 90, 255) : Color.White, 0.5f);
            Text($"ROUND {s.Round}", tx, 108 * u, 24, new Color(220, 220, 230, 220), 0.5f);
        }

        DrawAnnounce();
    }

    bool training;
    string trainingInfo;
    public void SetTraining(bool on, string info) { training = on; trainingInfo = info; }

    void DrawAnnounce()
    {
        if (bigTime > bigDur || string.IsNullOrEmpty(bigText)) return;
        int w = GetScreenWidth(), h = GetScreenHeight();
        float t = bigTime;
        float scaleIn = MathF.Min(1, t / 0.12f);
        float pop = 1 + 0.35f * (1 - scaleIn);
        float fadeOut = Math.Clamp((bigDur - t) / 0.3f, 0, 1);
        var c = new Color(bigColor.R, bigColor.G, bigColor.B, (byte)(255 * fadeOut));
        float size = 150 * pop;
        float y = h * 0.36f - size * UiScale * 0.1f;
        Text(bigText, w / 2f, y, size, c, 0.5f);
        if (!string.IsNullOrEmpty(subText))
            Text(subText, w / 2f, y + size * UiScale + 4, 44, new Color(255, 255, 255, (int)(230 * fadeOut)), 0.5f);
    }

    // =====================================================================
    // Shaders
    // =====================================================================
    const string VertexShader = @"#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
in vec3 vertexNormal;
uniform mat4 mvp;
uniform mat4 matModel;
uniform mat4 matNormal;
out vec3 fragPosition;
out vec2 fragTexCoord;
out vec3 fragNormal;
void main()
{
    fragPosition = vec3(matModel * vec4(vertexPosition, 1.0));
    fragTexCoord = vertexTexCoord;
    fragNormal = normalize(vec3(matNormal * vec4(vertexNormal, 0.0)));
    gl_Position = mvp * vec4(vertexPosition, 1.0);
}";

    const string FragmentShader = @"#version 330
in vec3 fragPosition;
in vec2 fragTexCoord;
in vec3 fragNormal;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec3 viewPos;
uniform vec3 sunDir;
uniform vec3 sunColor;
uniform vec3 skyAmb;
uniform vec3 groundAmb;
uniform vec3 rimColor;
uniform int pointCount;
uniform vec3 pointPos[6];
uniform vec3 pointColor[6];
uniform float pointRange[6];
uniform vec3 fogColor;
uniform float fogDensity;
uniform vec3 emissive;
uniform vec2 tiling;
uniform float specPower;
uniform float specStrength;
out vec4 finalColor;
void main()
{
    vec4 tex = texture(texture0, fragTexCoord * tiling);
    vec3 albedo = pow(tex.rgb * colDiffuse.rgb, vec3(2.2));
    vec3 N = normalize(fragNormal);
    vec3 V = normalize(viewPos - fragPosition);
    vec3 L = normalize(-sunDir);
    float ndl = max(dot(N, L), 0.0);
    vec3 H = normalize(L + V);
    float spec = pow(max(dot(N, H), 0.0), specPower) * specStrength;
    vec3 col = albedo * mix(groundAmb, skyAmb, N.y * 0.5 + 0.5);
    col += (albedo * ndl + spec * ndl) * sunColor;
    for (int i = 0; i < 6; i++)
    {
        if (i >= pointCount) break;
        vec3 d = pointPos[i] - fragPosition;
        float dist = length(d);
        vec3 l = d / max(dist, 0.0001);
        float att = clamp(1.0 - dist / pointRange[i], 0.0, 1.0);
        att *= att;
        float nl = max(dot(N, l), 0.0);
        vec3 h = normalize(l + V);
        float sp = pow(max(dot(N, h), 0.0), specPower) * specStrength;
        col += (albedo * nl + sp * nl) * pointColor[i] * att;
    }
    float rim = pow(1.0 - max(dot(N, V), 0.0), 3.0);
    col += rim * rimColor * (0.5 + 0.5 * albedo);
    col += emissive;
    float dist = length(viewPos - fragPosition);
    float fog = 1.0 - exp(-pow(dist * fogDensity, 2.0));
    col = mix(col, fogColor, clamp(fog, 0.0, 1.0));
    col = (col * (2.51 * col + 0.03)) / (col * (2.43 * col + 0.59) + 0.14);
    col = pow(clamp(col, 0.0, 1.0), vec3(1.0 / 2.2));
    finalColor = vec4(col, tex.a * colDiffuse.a);
}";
}
