namespace IronCourt;

// CPU opponent. Runs outside the simulation and just produces button presses,
// exactly like a human player would. It mixes high, mid, low and overhead attacks
// and blocks at the right height when it reacts in time.
public sealed class CpuBrain
{
    readonly Random rng;
    Btn held;          // buttons currently held (movement / block / crouch)
    int holdFrames;    // how long to keep the current plan
    Btn pendingAttack;
    int attackDelay;
    public int Level = 1; // 0 easy, 1 normal, 2 hard

    public CpuBrain(int seed = 1234) { rng = new Random(seed); }

    public void Reset() { held = Btn.None; holdFrames = 0; pendingAttack = Btn.None; attackDelay = 0; }

    public Btn Think(in MatchState s, int me)
    {
        Fighter f = me == 0 ? s.P0 : s.P1;
        Fighter o = me == 0 ? s.P1 : s.P0;
        if (s.Phase != Phase.Fight) { Reset(); return Btn.None; }

        int dist = Math.Abs(o.X - f.X);
        Btn fwd = o.X >= f.X ? Btn.Right : Btn.Left;
        Btn back = fwd == Btn.Right ? Btn.Left : Btn.Right;
        Btn output = Btn.None;

        // Fire a delayed attack (simulates reaction time).
        if (pendingAttack != Btn.None && --attackDelay <= 0) { output |= pendingAttack; held &= ~(Btn.Block); pendingAttack = Btn.None; }

        // Continue combos after a confirmed hit.
        if (f.State == FState.Attack && f.AttackHit && f.CancelWindow > 6 && o.State == FState.Hitstun && rng.NextDouble() < 0.10 + 0.12 * Level)
        {
            output |= f.Attack switch
            {
                AttackId.FrontPunch => rng.NextDouble() < 0.5 ? Btn.BackPunch : Btn.FrontKick,
                AttackId.CrouchPunch => Btn.Down | (rng.NextDouble() < 0.5 ? Btn.BackKick : Btn.BackPunch),
                AttackId.LowKick => Btn.Down | Btn.BackKick,
                AttackId.FrontKick => Btn.BackKick,
                _ => Btn.BackKick,
            };
        }

        // Anti-air: uppercut a jumping opponent.
        if (o.Y > 400 && dist < 1100 && f.State is FState.Idle or FState.Walk or FState.Crouch && rng.NextDouble() < 0.04 + 0.05 * Level)
            Queue(Btn.Down | Btn.BackPunch);

        // React to incoming attacks with the right block: crouch for lows, stand for overheads.
        bool threatened = o.State == FState.Attack && o.Attack != AttackId.None && dist < 1600;
        if (threatened && (held & Btn.Block) == 0 && rng.NextDouble() < 0.07 + 0.09 * Level)
        {
            var h = Sim.Attacks[(int)o.Attack].Height;
            bool reads = rng.NextDouble() < 0.45 + 0.25 * Level;           // did it read the height correctly?
            bool crouch = h == Height.Low ? reads : h == Height.Overhead ? !reads : rng.NextDouble() < 0.3;
            held = Btn.Block | (crouch ? Btn.Down : Btn.None);
            holdFrames = 18 + rng.Next(10);
        }

        if (--holdFrames <= 0)
        {
            double r = rng.NextDouble();
            held = Btn.None;
            holdFrames = 6 + rng.Next(14 - 3 * Level);
            if (dist > 1500)
            {
                if (r < 0.75) held = fwd;
                else if (r < 0.85) { held = fwd | Btn.Up; holdFrames = 4; }
            }
            else if (dist > 950)
            {
                if (r < 0.18) Queue(Btn.FrontKick);
                else if (r < 0.26) Queue(Btn.Down | Btn.BackKick);          // sweep
                else if (r < 0.32) Queue(Btn.BackKick);
                else if (r < 0.60) held = fwd;
                else if (r < 0.70) held = back;
                else if (r < 0.78) { held = fwd | Btn.Up; holdFrames = 4; }
            }
            else
            {
                if (r < 0.16) Queue(Btn.FrontPunch);                         // high
                else if (r < 0.24) Queue(Btn.BackPunch);                     // high
                else if (r < 0.32) Queue(Btn.Down | Btn.FrontPunch);         // mid
                else if (r < 0.40) Queue(Btn.Down | Btn.FrontKick);          // low
                else if (r < 0.46) Queue(fwd | Btn.BackPunch);               // overhead
                else if (r < 0.52) Queue(Btn.FrontKick);                     // mid
                else if (r < 0.56) Queue(Btn.Down | Btn.BackKick);           // sweep
                else if (r < 0.70) { held = Btn.Block; holdFrames += 10; }
                else if (r < 0.80) { held = Btn.Block | Btn.Down; holdFrames += 10; }
                else if (r < 0.88) held = back;
                else { held = Btn.Up; holdFrames = 4; }
            }
        }

        // Jump kick on the way down.
        if (f.State == FState.Air && f.VY < 40 && rng.NextDouble() < 0.15) output |= Btn.FrontKick;

        return output | held;
    }

    void Queue(Btn attack)
    {
        pendingAttack = attack;
        attackDelay = 1 + rng.Next(Math.Max(1, 6 - 2 * Level));
    }
}
