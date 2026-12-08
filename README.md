# Iron Court

A 2D fighting game with realistic physics, sound and graphics, made to be playable by blind players: speech through NVDA (the Windows voice when NVDA is not running), an announcer, and sound that tells you where everything is.

- `game/`: the C++ game: the fight simulation, CPU opponent, audio and acoustics, ragdolls, blood and environment physics.
- `game/app/`: the playable renderer (raylib).
- `IronCourt/`: the first C# version.
- `ROADMAP.md`: what is done and tested, and what comes next. `docs/RIG.md`: how the fighters' bodies work.

## Building

`build-game.ps1` builds the game and `build-tests.ps1` builds and runs the tests. You need raylib, Jolt Physics and NVIDIA RTXPT next to this folder, and the assets (CC0 textures, sounds and models from Poly Haven, BigSoundBank, BodyParts3D and MakeHuman). They aren't included here because of their size.
