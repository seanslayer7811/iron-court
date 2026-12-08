"""Iron Court - generates the announcer with Chatterbox (Resemble AI, MIT licence), an AI voice model
with an 'exaggeration' control for intense, hyped delivery. Runs on the GPU.

Called by make_ai_announcer.ps1; reads the game name from assets/game.ini.
Each line is generated several times (AI voices vary take to take); take 1 goes in assets/announcer,
the others in assets/announcer/takes so you can swap in a favourite by renaming it.
"""
import argparse, configparser, os, sys

ap = argparse.ArgumentParser()
ap.add_argument("--root", required=True)
ap.add_argument("--takes", type=int, default=3)
ap.add_argument("--voice", default="", help="optional reference clip (10-20 s of a voice you have the rights to)")
ap.add_argument("--exaggeration", type=float, default=0.9)
ap.add_argument("--pace", type=float, default=0.3, help="cfg weight: lower = slower, more dramatic")
args = ap.parse_args()

ini = configparser.ConfigParser()
with open(os.path.join(args.root, "assets", "game.ini"), encoding="utf-8-sig") as f:
    ini.read_string("[game]\n" + f.read())
name = ini.get("game", "name", fallback="Iron Court").strip()

lines = {
    "title": f"{name}!",
    "welcome": f"Welcome... to {name}!",
    "press_start": "Press start!",
    "round_1": "Round one!",
    "round_2": "Round two!",
    "round_3": "Round three!",
    "final_round": "Final round!",
    "fight": "Fight!",
    "ko": "Knockout!",
    "time": "Time!",
    "draw": "Draw!",
    "p1_wins": "Player one wins!",
    "p2_wins": "Player two wins!",
    "you_win": "You win!",
    "you_lose": "You lose!",
    "perfect": "Perfect!",
    "training": "Training mode.",
    "choose": "Choose your fighter!",
}

import torch, torchaudio as ta
from chatterbox.tts import ChatterboxTTS

device = "cuda" if torch.cuda.is_available() else "cpu"
print(f"Loading Chatterbox on {device} ...")
model = ChatterboxTTS.from_pretrained(device=device)

out = os.path.join(args.root, "assets", "announcer")
takes_dir = os.path.join(out, "takes")
os.makedirs(takes_dir, exist_ok=True)
for key, text in lines.items():
    for t in range(1, args.takes + 1):
        torch.manual_seed(1000 * t + len(key))
        kw = dict(exaggeration=args.exaggeration, cfg_weight=args.pace)
        if args.voice:
            kw["audio_prompt_path"] = args.voice
        wav = model.generate(text, **kw)
        path = os.path.join(out, f"{key}.wav") if t == 1 else os.path.join(takes_dir, f"{key}_take{t}.wav")
        ta.save(path, wav.cpu(), model.sr)
    print(f"  {key:12s} -> {text}")

with open(os.path.join(out, "name.txt"), "w", encoding="utf-8") as f:
    f.write(name)
print(f"Done: {len(lines)} lines x {args.takes} takes in {out}")
