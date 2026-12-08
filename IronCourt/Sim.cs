// Deterministic fight simulation.
// Rules for keeping this rollback-ready:
//  - Only integers in game state (1000 units = 1 metre).
//  - The only inputs are the two Btn values passed to Step().
//  - MatchState is a plain copyable struct-of-structs (Clone() = full snapshot).
//  - No randomness, clocks, or floats inside Step().
//
// Traditional fighting game rules:
//  - Every attack has a height: High, Mid, Low or Overhead.
//  - Two blocks: standing block (hold Block) and crouching block (hold Block + Down).
//      High     - blocked standing or crouching; whiffs completely over a crouching opponent.
//      Mid      - blocked standing or crouching; hits crouching opponents.
//      Low      - must be blocked crouching. Standing block loses.
//      Overhead - must be blocked standing. Crouching block loses. All jump attacks are overheads.
//  - You can't block in the air.
//  - Sweeps and launchers knock down; a knocked-down fighter can't be hit until they stand up.
namespace IronCourt;

// Mortal Kombat style buttons: four attacks plus a dedicated block button.
[Flags]
public enum Btn : ushort
{
    None = 0, Left = 1, Right = 2, Up = 4, Down = 8,
    FrontPunch = 16, BackPunch = 32, FrontKick = 64, BackKick = 128,
    Block = 256,
    Attacks = FrontPunch | BackPunch | FrontKick | BackKick,
}

public enum FState : byte { Idle, Walk, Crouch, JumpSquat, Air, Attack, Hitstun, Blockstun, Land, Knockdown, KO, Win }

public enum AttackId : byte
{
    None,
    FrontPunch, BackPunch, FrontKick, BackKick,      // standing
    AirKick,                                         // any attack in the air
    CrouchPunch, Uppercut, LowKick, Sweep,           // crouching (hold down)
    Overhead,                                        // forward + back punch
}

public enum Height : byte { High, Mid, Low, Overhead }

public enum Phase : byte { Intro, Fight, KO, MatchOver }
public enum Surface : byte { Grass, Dirt, Gravel, Water, Stone, Metal, Wood, Sand, Snow, Mud, Tile }

public enum EvType : byte
{
    RoundIntro, FightStart, Footstep, Jump, Land, Startup, Swing, Hit, Block,
    KO, BodyFall, GetUp, TimeUp, RoundWin, MatchWin, LowHealth, ComboEnd, Crouch, Refill,
    WrongGuard,   // victim was blocking, but at the wrong height (e.g. standing against a low)
}

public struct SimEvent
{
    public EvType Type;
    public int Player;   // who caused / owns the event
    public int X, Y;     // world position (sim units)
    public int Value;    // event data (attack id, round number, surface, combo damage...)
    public int Value2;   // extra data (damage, surface, combo hits, crouching block...)
}

public sealed class AttackData
{
    public string Name;
    public Height Height;
    public int Startup, Active, Recovery;
    public int Damage, Chip, Hitstun, Blockstun, Hitstop, Push;
    public int HitX0, HitX1, HitY0, HitY1;   // hitbox relative to fighter (x is along facing)
    public bool Heavy, Knockdown, Launch, Crouching, Light;
    public int Total => Startup + Active + Recovery;
}

public struct Fighter
{
    public int X, Y, VX, VY, PushVX;
    public int Facing;              // +1 faces right, -1 faces left
    public FState State;
    public int StateFrame;
    public AttackId Attack;
    public bool AttackHit;          // current attack already connected
    public bool AirAttackUsed;
    public bool CrouchBlock;        // current blockstun started from a crouch
    public bool Launched;           // airborne from a launcher: lands in a knockdown
    public int Health;
    public int Stun;                // remaining hit/block stun
    public int JumpDir;
    public int WalkDist;            // distance accumulator for footsteps
    public int Combo;               // hits in current combo (as attacker)
    public int ComboDamage;
    public int CancelWindow;
    public AttackId Buffered;       // buffered button (resolved to a move when it starts)
    public int BufferTimer;
    public int Wins;
    public Btn PrevInput;
    public int LandFrames;
    public bool LowWarned;
    public int RefillTimer;         // training: frames until health refills
}

public struct MatchState
{
    public Fighter P0, P1;
    public Phase Phase;
    public int PhaseFrame;
    public int Round;
    public int Timer;               // frames left in round
    public int Hitstop;
    public int RoundWinner;         // -1 none / draw
    public int Frame;

    public MatchState Clone() => this; // struct copy is a full snapshot
}

public static class Stage
{
    public const int SurfaceCount = 11;

    // Floor materials across the courtyard, left to right. Each zone ends at the given x (sim units).
    // Fighters start at -1800 / +1800, both on the stone court.
    public static readonly (int End, Surface Surface)[] Layout =
    {
        (-5400, Surface.Grass),   // garden lawn at the far left
        (-4300, Surface.Dirt),    // bare earth path
        (-3200, Surface.Gravel),  // gravel path
        (-2300, Surface.Water),   // shallow stream crossing
        ( 2300, Surface.Stone),   // stone court (centre)
        ( 3100, Surface.Metal),   // iron drain grate
        ( 4800, Surface.Wood),    // wooden deck
        (int.MaxValue, Surface.Sand), // raked sand garden at the far right
    };

    /// Training "floor test": the whole stage becomes one surface. Null = normal layout.
    /// (A fixed setting for the session, not part of the rollback state.)
    public static Surface? Override;

    public static Surface SurfaceAt(int x)
    {
        if (Override.HasValue) return Override.Value;
        foreach (var z in Layout) if (x < z.End) return z.Surface;
        return Surface.Stone;
    }

    public static string Name(Surface s) => s switch
    {
        Surface.Grass => "grass", Surface.Dirt => "dirt", Surface.Gravel => "gravel", Surface.Water => "shallow water",
        Surface.Stone => "stone", Surface.Metal => "metal grate", Surface.Wood => "wood", Surface.Sand => "sand",
        Surface.Snow => "snow", Surface.Mud => "mud", _ => "tile",
    };

    /// Zones in metres for drawing: (x0, x1, surface).
    public static IEnumerable<(float X0, float X1, Surface S)> Zones(float farLeft, float farRight)
    {
        if (Override.HasValue) { yield return (farLeft, farRight, Override.Value); yield break; }
        float x0 = farLeft;
        foreach (var z in Layout)
        {
            float x1 = z.End == int.MaxValue ? farRight : z.End / 1000f;
            yield return (x0, x1, z.Surface);
            x0 = x1;
        }
    }
}

public sealed class Sim
{
    public const int FPS = 60;
    public const int MaxHealth = 1000;
    public const int StageHalf = 6800;
    public const int BodyHalf = 280;
    public const int BodyHeight = 1750;
    public const int CrouchHeight = 1100;
    public const int PushWidth = 560;
    public const int MaxSeparation = 8200;
    public const int RoundSeconds = 99;
    public const int WinsNeeded = 2;
    public const int KnockdownFrames = 55;
    const int Gravity = 11;
    const int JumpVel = 190;
    const int JumpX = 52;
    const int WalkFwd = 48;
    const int WalkBack = 36;
    const int Friction = 8;
    const int StepStride = 560;

    // Training options (not part of the rollback state; fixed for a session).
    public bool Training;
    public bool TrainingRefill = true;

    public static readonly AttackData[] Attacks =
    {
        null,
        new AttackData { Name = "front punch", Height = Height.High, Light = true, Startup = 4, Active = 3, Recovery = 9,
                         Damage = 45, Chip = 0, Hitstun = 15, Blockstun = 11, Hitstop = 7, Push = 60,
                         HitX0 = 150, HitX1 = 820, HitY0 = 1150, HitY1 = 1520 },
        new AttackData { Name = "back punch", Height = Height.High, Heavy = true, Startup = 10, Active = 4, Recovery = 18,
                         Damage = 105, Chip = 10, Hitstun = 23, Blockstun = 16, Hitstop = 11, Push = 130,
                         HitX0 = 150, HitX1 = 920, HitY0 = 1150, HitY1 = 1520 },
        new AttackData { Name = "front kick", Height = Height.Mid, Startup = 7, Active = 4, Recovery = 15,
                         Damage = 75, Chip = 5, Hitstun = 19, Blockstun = 14, Hitstop = 9, Push = 100,
                         HitX0 = 200, HitX1 = 1100, HitY0 = 550, HitY1 = 1080 },
        new AttackData { Name = "back kick", Height = Height.High, Heavy = true, Startup = 12, Active = 4, Recovery = 21,
                         Damage = 120, Chip = 12, Hitstun = 25, Blockstun = 18, Hitstop = 13, Push = 170,
                         HitX0 = 250, HitX1 = 1200, HitY0 = 1150, HitY1 = 1650 },
        new AttackData { Name = "jump kick", Height = Height.Overhead, Startup = 5, Active = 14, Recovery = 0,
                         Damage = 75, Chip = 5, Hitstun = 19, Blockstun = 13, Hitstop = 9, Push = 90,
                         HitX0 = 100, HitX1 = 860, HitY0 = 80, HitY1 = 800 },
        new AttackData { Name = "crouching punch", Height = Height.Mid, Light = true, Crouching = true, Startup = 4, Active = 3, Recovery = 8,
                         Damage = 35, Chip = 0, Hitstun = 14, Blockstun = 10, Hitstop = 6, Push = 50,
                         HitX0 = 150, HitX1 = 780, HitY0 = 600, HitY1 = 1000 },
        new AttackData { Name = "uppercut", Height = Height.Mid, Heavy = true, Crouching = true, Launch = true, Startup = 9, Active = 5, Recovery = 24,
                         Damage = 110, Chip = 10, Hitstun = 30, Blockstun = 18, Hitstop = 12, Push = 60,
                         HitX0 = 100, HitX1 = 700, HitY0 = 700, HitY1 = 1950 },
        new AttackData { Name = "low kick", Height = Height.Low, Light = true, Crouching = true, Startup = 5, Active = 3, Recovery = 11,
                         Damage = 40, Chip = 3, Hitstun = 15, Blockstun = 11, Hitstop = 7, Push = 70,
                         HitX0 = 200, HitX1 = 1050, HitY0 = 0, HitY1 = 400 },
        new AttackData { Name = "sweep", Height = Height.Low, Heavy = true, Crouching = true, Knockdown = true, Startup = 11, Active = 4, Recovery = 24,
                         Damage = 85, Chip = 8, Hitstun = 20, Blockstun = 15, Hitstop = 10, Push = 90,
                         HitX0 = 250, HitX1 = 1250, HitY0 = 0, HitY1 = 350 },
        new AttackData { Name = "overhead", Height = Height.Overhead, Heavy = true, Startup = 18, Active = 4, Recovery = 16,
                         Damage = 90, Chip = 9, Hitstun = 22, Blockstun = 15, Hitstop = 12, Push = 110,
                         HitX0 = 150, HitX1 = 880, HitY0 = 900, HitY1 = 1750 },
    };

    public static string HeightName(Height h) => h switch
    {
        Height.High => "high", Height.Mid => "mid", Height.Low => "low", _ => "overhead",
    };

    public MatchState S;
    public readonly List<SimEvent> Events = new();

    public Sim() { NewMatch(); }

    public void NewMatch()
    {
        Training = false;
        S = default;
        S.Round = 1;
        ResetRound();
    }

    public void NewTraining()
    {
        Training = true;
        S = default;
        S.Round = 1;
        ResetRound();
        S.Phase = Phase.Fight;
    }

    /// Training: put both fighters back at their starting marks.
    public void ResetPositions()
    {
        S.P0 = NewFighter(-1800, 1, S.P0.Wins);
        S.P1 = NewFighter(1800, -1, S.P1.Wins);
        S.Hitstop = 0;
    }

    void ResetRound()
    {
        ResetPositions();
        S.Phase = Phase.Intro;
        S.PhaseFrame = 0;
        S.Timer = RoundSeconds * FPS;
        S.RoundWinner = -1;
    }

    static Fighter NewFighter(int x, int facing, int wins) => new Fighter
    {
        X = x, Facing = facing, Health = MaxHealth, State = FState.Idle, Wins = wins,
    };

    ref Fighter F(int i) { if (i == 0) return ref S.P0; return ref S.P1; }

    void Emit(EvType t, int player, int x, int y, int value = 0, int value2 = 0)
        => Events.Add(new SimEvent { Type = t, Player = player, X = x, Y = y, Value = value, Value2 = value2 });

    public void Step(Btn in0, Btn in1)
    {
        Events.Clear();
        S.Frame++;
        S.PhaseFrame++;

        switch (S.Phase)
        {
            case Phase.Intro:
                if (S.PhaseFrame == 1) Emit(EvType.RoundIntro, -1, 0, 0, S.Round);
                if (S.PhaseFrame == 75) Emit(EvType.FightStart, -1, 0, 0);
                UpdateFighters(Btn.None, Btn.None);
                if (S.PhaseFrame >= 95) { S.Phase = Phase.Fight; S.PhaseFrame = 0; }
                return;

            case Phase.Fight:
                if (S.Hitstop > 0) { S.Hitstop--; KeepBuffer(ref S.P0, in0); KeepBuffer(ref S.P1, in1); return; }
                if (S.Timer > 0 && !Training) S.Timer--;
                UpdateFighters(in0, in1);
                if (Training) TrainingRefills();
                else if (S.Phase == Phase.Fight && S.Timer == 0) TimeUp();
                return;

            case Phase.KO:
                if (S.Hitstop > 0) { S.Hitstop--; return; }
                UpdateFighters(Btn.None, Btn.None);
                if (S.PhaseFrame >= 170) EndRound();
                return;

            case Phase.MatchOver:
                UpdateFighters(Btn.None, Btn.None);
                return;
        }
    }

    void TrainingRefills()
    {
        for (int i = 0; i < 2; i++)
        {
            ref Fighter f = ref F(i);
            if (f.State == FState.Hitstun || f.State == FState.Blockstun || f.State == FState.Knockdown) continue;
            if (f.RefillTimer > 0 && --f.RefillTimer == 0 && TrainingRefill && f.Health < MaxHealth)
            {
                f.Health = MaxHealth;
                f.LowWarned = false;
                Emit(EvType.Refill, i, f.X, 0);
            }
        }
    }

    // During hitstop, still remember attack presses so combos feel responsive.
    void KeepBuffer(ref Fighter f, Btn b)
    {
        Btn pressed = b & ~f.PrevInput;
        f.PrevInput = b;
        AttackId a = PressedButton(pressed);
        if (a != AttackId.None) { f.Buffered = a; f.BufferTimer = 8; }
    }

    /// Which attack button was pressed (as its standing move id); resolved to the real move later.
    static AttackId PressedButton(Btn pressed)
    {
        if ((pressed & Btn.BackKick) != 0) return AttackId.BackKick;
        if ((pressed & Btn.BackPunch) != 0) return AttackId.BackPunch;
        if ((pressed & Btn.FrontKick) != 0) return AttackId.FrontKick;
        if ((pressed & Btn.FrontPunch) != 0) return AttackId.FrontPunch;
        return AttackId.None;
    }

    /// Button + stance + direction -> move. Down = crouching moves, forward + back punch = overhead.
    static AttackId Resolve(AttackId button, Btn held, int facing, bool airborne)
    {
        if (airborne) return AttackId.AirKick;
        bool down = (held & Btn.Down) != 0;
        bool forward = (held & (facing > 0 ? Btn.Right : Btn.Left)) != 0;
        if (down)
            return button switch
            {
                AttackId.FrontPunch => AttackId.CrouchPunch,
                AttackId.BackPunch => AttackId.Uppercut,
                AttackId.FrontKick => AttackId.LowKick,
                _ => AttackId.Sweep,
            };
        if (button == AttackId.BackPunch && forward) return AttackId.Overhead;
        return button;
    }

    void TimeUp()
    {
        Emit(EvType.TimeUp, -1, 0, 0);
        int w = S.P0.Health > S.P1.Health ? 0 : S.P1.Health > S.P0.Health ? 1 : -1;
        S.RoundWinner = w;
        if (w == 0) S.P0.Wins++; else if (w == 1) S.P1.Wins++;
        S.Phase = Phase.KO;
        S.PhaseFrame = 0;
        if (w >= 0) Emit(EvType.RoundWin, w, 0, 0, F(w).Wins);
    }

    void EndRound()
    {
        int w = S.RoundWinner;
        if (w >= 0 && F(w).Wins >= WinsNeeded)
        {
            S.Phase = Phase.MatchOver;
            S.PhaseFrame = 0;
            ref Fighter win = ref F(w);
            if (win.State != FState.KO) { win.State = FState.Win; win.StateFrame = 0; win.VX = 0; }
            Emit(EvType.MatchWin, w, win.X, 0);
            return;
        }
        S.Round++;
        ResetRound();
    }

    void UpdateFighters(Btn in0, Btn in1)
    {
        UpdateFighter(0, in0);
        UpdateFighter(1, in1);
        Physics(ref S.P0, 0);
        Physics(ref S.P1, 1);
        Separate();
        Hits();
        // Combo ends when the victim recovers.
        EndCombo(ref S.P0, S.P1, 0);
        EndCombo(ref S.P1, S.P0, 1);
    }

    void EndCombo(ref Fighter attacker, in Fighter victim, int ai)
    {
        if (attacker.Combo == 0 || victim.State == FState.Hitstun || victim.State == FState.KO) return;
        Emit(EvType.ComboEnd, ai, victim.X, 0, attacker.ComboDamage, attacker.Combo);
        attacker.Combo = 0;
        attacker.ComboDamage = 0;
    }

    static void FaceOpponent(ref Fighter f, in Fighter o)
    {
        if (o.X > f.X) f.Facing = 1; else if (o.X < f.X) f.Facing = -1;
    }

    void StartAttack(ref Fighter f, AttackId a, int i)
    {
        f.State = FState.Attack;
        f.Attack = a;
        f.StateFrame = 0;
        f.AttackHit = false;
        f.CancelWindow = 0;
        f.Buffered = AttackId.None;
        f.BufferTimer = 0;
        if (a != AttackId.AirKick) f.VX = 0;
        else f.AirAttackUsed = true;
        // the wind-up: lets players (and their ears) react to slow lows and overheads
        Emit(EvType.Startup, i, f.X, f.Y, (int)a, (int)Stage.SurfaceAt(f.X));
    }

    /// Traditional chains: light attacks cancel into anything heavier; front kick into the heavies;
    /// back punch into back kick, uppercut or sweep. Overheads, sweeps and launchers end a combo.
    static bool CanCancel(AttackId from, AttackId to)
    {
        var a = Attacks[(int)from];
        var b = Attacks[(int)to];
        if (from == AttackId.Overhead || from == AttackId.Sweep || from == AttackId.Uppercut || from == AttackId.AirKick) return false;
        if (to == AttackId.AirKick) return false;
        if (a.Light) return !b.Light || to != from;
        if (from == AttackId.FrontKick) return b.Heavy;
        if (from == AttackId.BackPunch) return to == AttackId.BackKick || to == AttackId.Uppercut || to == AttackId.Sweep;
        return false;
    }

    void UpdateFighter(int i, Btn b)
    {
        ref Fighter f = ref F(i);
        ref Fighter o = ref F(1 - i);

        Btn pressed = b & ~f.PrevInput;
        f.PrevInput = b;
        AttackId pa = PressedButton(pressed);
        if (pa != AttackId.None) { f.Buffered = pa; f.BufferTimer = 8; }
        else if (f.BufferTimer > 0 && --f.BufferTimer == 0) f.Buffered = AttackId.None;
        if (f.CancelWindow > 0) f.CancelWindow--;

        f.StateFrame++;
        bool holdDown = (b & Btn.Down) != 0, holdUp = (b & Btn.Up) != 0, holdBlock = (b & Btn.Block) != 0;

        switch (f.State)
        {
            case FState.Idle:
            case FState.Walk:
            case FState.Crouch:
            {
                FaceOpponent(ref f, o);
                Btn fwdBtn = f.Facing > 0 ? Btn.Right : Btn.Left;
                Btn backBtn = f.Facing > 0 ? Btn.Left : Btn.Right;
                if (f.Buffered != AttackId.None) { StartAttack(ref f, Resolve(f.Buffered, b, f.Facing, false), i); break; }
                if (holdUp && !holdBlock)
                {
                    f.State = FState.JumpSquat; f.StateFrame = 0; f.VX = 0;
                    f.JumpDir = ((b & Btn.Right) != 0 ? 1 : 0) - ((b & Btn.Left) != 0 ? 1 : 0);
                    break;
                }
                if (holdDown)
                {
                    if (f.State != FState.Crouch) Emit(EvType.Crouch, i, f.X, 0, (int)Stage.SurfaceAt(f.X));
                    SetState(ref f, FState.Crouch); f.VX = 0;
                    break;
                }
                bool fwd = (b & fwdBtn) != 0, back = (b & backBtn) != 0;
                if (holdBlock) { SetState(ref f, FState.Idle); f.VX = 0; }
                else if (fwd && !back) { SetState(ref f, FState.Walk); f.VX = WalkFwd * f.Facing; }
                else if (back && !fwd) { SetState(ref f, FState.Walk); f.VX = -WalkBack * f.Facing; }
                else { SetState(ref f, FState.Idle); f.VX = 0; }

                if (f.State == FState.Walk)
                {
                    f.WalkDist += Math.Abs(f.VX);
                    if (f.WalkDist >= StepStride) { f.WalkDist -= StepStride; Emit(EvType.Footstep, i, f.X, 0, (int)Stage.SurfaceAt(f.X)); }
                }
                break;
            }
            case FState.JumpSquat:
                f.VX = 0;
                if (f.StateFrame >= 4)
                {
                    f.State = FState.Air; f.StateFrame = 0;
                    f.VY = JumpVel; f.VX = f.JumpDir * JumpX;
                    f.AirAttackUsed = false;
                    Emit(EvType.Jump, i, f.X, 0, (int)Stage.SurfaceAt(f.X));
                }
                break;

            case FState.Air:
                if (f.Buffered != AttackId.None && !f.AirAttackUsed && f.Y > 150) StartAttack(ref f, AttackId.AirKick, i);
                break;

            case FState.Attack:
            {
                AttackData d = Attacks[(int)f.Attack];
                if (f.StateFrame == d.Startup) Emit(EvType.Swing, i, f.X + f.Facing * 500, d.HitY1, (int)f.Attack, (int)Stage.SurfaceAt(f.X));
                bool lunge = f.Attack == AttackId.BackPunch || f.Attack == AttackId.BackKick || f.Attack == AttackId.Overhead || f.Attack == AttackId.Sweep;
                if (lunge && f.StateFrame < d.Startup) f.VX = 20 * f.Facing;
                else if (f.Attack != AttackId.AirKick) f.VX = 0;

                if (f.AttackHit && f.CancelWindow > 0 && f.Buffered != AttackId.None)
                {
                    var next = Resolve(f.Buffered, b, f.Facing, false);
                    if (CanCancel(f.Attack, next)) { StartAttack(ref f, next, i); break; }
                }
                if (f.Attack != AttackId.AirKick && f.StateFrame >= d.Total)
                {
                    SetState(ref f, d.Crouching && holdDown ? FState.Crouch : FState.Idle);
                    f.Attack = AttackId.None;
                }
                if (f.Attack == AttackId.AirKick && f.StateFrame >= d.Startup + d.Active) { f.State = FState.Air; f.Attack = AttackId.None; }
                break;
            }
            case FState.Hitstun:
            case FState.Blockstun:
                if (--f.Stun <= 0)
                {
                    if (f.Y > 0) { f.State = FState.Air; f.AirAttackUsed = true; }
                    else if (holdDown && (f.State != FState.Blockstun || f.CrouchBlock)) SetState(ref f, FState.Crouch);
                    else SetState(ref f, FState.Idle);
                    f.StateFrame = 0;
                }
                break;

            case FState.Land:
                f.VX = 0;
                if (f.StateFrame >= f.LandFrames) SetState(ref f, FState.Idle);
                break;

            case FState.Knockdown:
                f.VX = 0;
                if (f.StateFrame >= KnockdownFrames)
                {
                    SetState(ref f, FState.Idle);
                    Emit(EvType.GetUp, i, f.X, 0, (int)Stage.SurfaceAt(f.X));
                }
                break;

            case FState.KO:
            case FState.Win:
                break;
        }
    }

    static void SetState(ref Fighter f, FState s)
    {
        if (f.State != s) { f.State = s; f.StateFrame = 0; }
    }

    void Physics(ref Fighter f, int i)
    {
        bool airborne = f.Y > 0 || f.State == FState.Air || (f.State == FState.Attack && f.Attack == AttackId.AirKick);
        f.X += f.VX + f.PushVX;
        if (f.PushVX > 0) f.PushVX = Math.Max(0, f.PushVX - Friction);
        else if (f.PushVX < 0) f.PushVX = Math.Min(0, f.PushVX + Friction);

        if (airborne)
        {
            f.VY -= Gravity;
            f.Y += f.VY;
            if (f.Y <= 0)
            {
                f.Y = 0; f.VY = 0;
                int surf = (int)Stage.SurfaceAt(f.X);
                if (f.State == FState.KO)
                {
                    f.VX = 0;
                    Emit(EvType.BodyFall, i, f.X, 0, surf);
                }
                else if (f.Launched || (f.State == FState.Hitstun && f.Stun > 0 && f.Launched))
                {
                    // launched fighters crash to the ground and are knocked down
                    f.Launched = false;
                    f.State = FState.Knockdown; f.StateFrame = 0; f.VX = 0; f.Stun = 0; f.Attack = AttackId.None;
                    Emit(EvType.BodyFall, i, f.X, 0, surf);
                }
                else if (f.State == FState.Hitstun)
                {
                    f.VX = 0;
                    Emit(EvType.Land, i, f.X, 0, surf, 1);
                }
                else
                {
                    f.State = FState.Land; f.StateFrame = 0; f.Attack = AttackId.None; f.VX = 0;
                    f.LandFrames = f.AirAttackUsed ? 7 : 4;
                    Emit(EvType.Land, i, f.X, 0, surf);
                }
            }
        }
        if (f.State == FState.KO && f.Y == 0) f.VX = 0;
    }

    void Separate()
    {
        ref Fighter a = ref S.P0;
        ref Fighter b = ref S.P1;
        bool vertOverlap = Math.Abs(a.Y - b.Y) < 1100 && a.State != FState.KO && b.State != FState.KO;
        int dx = b.X - a.X;
        if (vertOverlap && Math.Abs(dx) < PushWidth)
        {
            int dir = dx != 0 ? Math.Sign(dx) : a.Facing;
            int overlap = PushWidth - Math.Abs(dx);
            a.X -= dir * (overlap / 2);
            b.X += dir * (overlap - overlap / 2);
        }
        ClampStage(ref a, ref b);
        ClampStage(ref b, ref a);

        dx = b.X - a.X;
        if (Math.Abs(dx) > MaxSeparation)
        {
            int excess = Math.Abs(dx) - MaxSeparation;
            int dir = Math.Sign(dx);
            a.X += dir * (excess / 2);
            b.X -= dir * (excess - excess / 2);
        }
    }

    static void ClampStage(ref Fighter f, ref Fighter other)
    {
        if (f.X > StageHalf)
        {
            int over = f.X - StageHalf; f.X = StageHalf;
            if (Math.Abs(other.X - f.X) < PushWidth) other.X -= over;
            if (f.PushVX > 0 && other.State == FState.Attack) other.PushVX -= f.PushVX / 2;
            if (f.PushVX > 0) f.PushVX = 0;
        }
        else if (f.X < -StageHalf)
        {
            int over = -StageHalf - f.X; f.X = -StageHalf;
            if (Math.Abs(other.X - f.X) < PushWidth) other.X += over;
            if (f.PushVX < 0 && other.State == FState.Attack) other.PushVX -= f.PushVX / 2;
            if (f.PushVX < 0) f.PushVX = 0;
        }
    }

    /// Crouching hurtbox: crouching, crouch-blocking, or doing a crouching attack.
    public static bool IsCrouched(in Fighter f) =>
        f.State == FState.Crouch ||
        (f.State == FState.Blockstun && f.CrouchBlock) ||
        (f.State == FState.Attack && f.Attack != AttackId.None && Attacks[(int)f.Attack].Crouching);

    bool HitboxActive(in Fighter f, out AttackData d)
    {
        d = null;
        if (f.State != FState.Attack || f.AttackHit) return false;
        d = Attacks[(int)f.Attack];
        return f.StateFrame >= d.Startup && f.StateFrame < d.Startup + d.Active;
    }

    static bool Overlaps(in Fighter att, AttackData d, in Fighter def)
    {
        if (def.State == FState.KO || def.State == FState.Knockdown) return false;   // can't hit a downed fighter
        int x0 = att.X + att.Facing * d.HitX0, x1 = att.X + att.Facing * d.HitX1;
        if (x0 > x1) (x0, x1) = (x1, x0);
        int y0 = att.Y + d.HitY0, y1 = att.Y + d.HitY1;
        int hx0 = def.X - BodyHalf, hx1 = def.X + BodyHalf;
        int hy0 = def.Y, hy1 = def.Y + (IsCrouched(def) ? CrouchHeight : BodyHeight);
        return x0 < hx1 && x1 > hx0 && y0 < hy1 && y1 > hy0;
    }

    void Hits()
    {
        bool h0 = HitboxActive(S.P0, out var d0) && Overlaps(S.P0, d0, S.P1);
        bool h1 = HitboxActive(S.P1, out var d1) && Overlaps(S.P1, d1, S.P0);
        // Resolve simultaneously so trades are fair.
        if (h0) ApplyHit(0, d0);
        if (h1) ApplyHit(1, d1);
    }

    /// The blocking rules. Returns true if this guard stops this height.
    public static bool GuardStops(Height h, bool crouchingGuard) => h switch
    {
        Height.Low => crouchingGuard,
        Height.Overhead => !crouchingGuard,
        _ => true,   // high and mid: either block
    };

    void ApplyHit(int ai, AttackData d)
    {
        ref Fighter a = ref F(ai);
        ref Fighter v = ref F(1 - ai);
        a.AttackHit = true;
        a.CancelWindow = 14;
        int attackId = (int)a.Attack;

        bool canBlock = v.Y == 0 && (v.State == FState.Idle || v.State == FState.Walk || v.State == FState.Crouch || v.State == FState.Blockstun);
        bool guarding = canBlock && (v.PrevInput & Btn.Block) != 0;
        bool crouchingGuard = (v.PrevInput & Btn.Down) != 0 || IsCrouched(v);
        bool blocked = guarding && GuardStops(d.Height, crouchingGuard);

        int hx = (a.X + v.X) / 2 + a.Facing * 80;
        int hy = a.Y + (d.HitY0 + d.HitY1) / 2;

        if (blocked)
        {
            v.CrouchBlock = crouchingGuard;
            v.State = FState.Blockstun; v.StateFrame = 0;
            v.Stun = d.Blockstun;
            v.Health = Math.Max(1, v.Health - d.Chip);
            v.PushVX = a.Facing * (d.Push * 3 / 4);
            v.VX = 0;
            v.Facing = -a.Facing;
            v.RefillTimer = 90;
            S.Hitstop = Math.Max(S.Hitstop, d.Hitstop * 2 / 3);
            Emit(EvType.Block, ai, hx, hy, attackId, crouchingGuard ? 1 : 0);
            return;
        }
        if (guarding) Emit(EvType.WrongGuard, 1 - ai, hx, hy, attackId, crouchingGuard ? 1 : 0);

        bool wasInStun = v.State == FState.Hitstun;
        a.Combo = wasInStun ? a.Combo + 1 : 1;
        if (!wasInStun) a.ComboDamage = 0;
        int scale = 100 - 12 * Math.Min(a.Combo - 1, 5);
        int dmg = d.Damage * scale / 100;
        a.ComboDamage += dmg;
        v.Health -= dmg;
        v.Facing = -a.Facing;
        v.PushVX = a.Facing * d.Push;
        v.VX = 0;
        v.Attack = AttackId.None;
        v.RefillTimer = 90;
        S.Hitstop = Math.Max(S.Hitstop, d.Hitstop);
        Emit(EvType.Hit, ai, hx, hy, attackId, dmg);

        if (v.Health <= 0 && Training) v.Health = 1;   // nobody is knocked out in training
        if (v.Health <= 0)
        {
            v.Health = 0;
            v.State = FState.KO; v.StateFrame = 0;
            v.VY = 150; v.VX = a.Facing * 45; v.PushVX = 0;
            if (v.Y == 0) v.Y = 1;
            a.Wins++;
            S.RoundWinner = ai;
            S.Phase = Phase.KO;
            S.PhaseFrame = 0;
            S.Hitstop = 34;
            Emit(EvType.KO, ai, v.X, hy, a.Wins);
            Emit(EvType.RoundWin, ai, 0, 0, a.Wins);
            return;
        }

        if (d.Launch || v.Y > 0)
        {
            // launched (or hit in the air): pops up and comes down in a knockdown if launched
            v.State = FState.Hitstun; v.StateFrame = 0; v.Stun = d.Hitstun;
            v.VY = d.Launch ? 170 : Math.Max(v.VY, 110);
            if (v.Y == 0) v.Y = 1;
            v.VX = a.Facing * (d.Launch ? 12 : 25);
            if (d.Launch) v.Launched = true;
        }
        else if (d.Knockdown)
        {
            // swept off their feet
            v.State = FState.Knockdown; v.StateFrame = 0; v.Stun = 0;
            Emit(EvType.BodyFall, 1 - ai, v.X, 0, (int)Stage.SurfaceAt(v.X));
        }
        else
        {
            v.State = FState.Hitstun; v.StateFrame = 0;
            v.Stun = d.Hitstun;
        }
        if (!Training && !v.LowWarned && v.Health <= MaxHealth / 4) { v.LowWarned = true; Emit(EvType.LowHealth, 1 - ai, v.X, 0); }
    }
}
