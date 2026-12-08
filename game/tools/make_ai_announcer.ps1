# Iron Court - AI announcer voice (Chatterbox by Resemble AI, MIT licence, runs offline on your RTX GPU).
# First run sets up Python packages (about 4 GB, once); later runs just regenerate the lines.
# Run again whenever you rename the game in assets\game.ini:
#     powershell -ExecutionPolicy Bypass -File tools\make_ai_announcer.ps1
# Options:
#     -Takes 5               more variations per line to choose from (assets\announcer\takes)
#     -Exaggeration 1.2      even more hype (0.5 = calm, 0.9 = default, up to ~2)
#     -Voice my_voice.wav    base the voice on a 10-20 s recording you have the rights to use
param(
    [int]$Takes = 3,
    [double]$Exaggeration = 0.9,
    [double]$Pace = 0.3,
    [string]$Voice = ""
)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$venv = "$env:USERPROFILE\Tools\voice-venv"
$py = "$venv\Scripts\python.exe"

if (-not (Test-Path $py)) {
    $base = (Get-Command python -ErrorAction Stop).Source
    Write-Host "Creating Python environment in $venv"
    & $base -m venv $venv
}
& $py -c "import chatterbox" 2>$null
if ($LASTEXITCODE -ne 0) {
    Write-Host "Installing Chatterbox (one time)..."
    & $py -m pip install --upgrade pip
    & $py -m pip install chatterbox-tts
    # swap in the CUDA build of the same torch version so it runs on the GPU
    $tv = (& $py -c "import torch; print(torch.__version__.split('+')[0])").Trim()
    & $py -m pip install "torch==$tv" "torchaudio==$tv" --index-url https://download.pytorch.org/whl/cu124 --force-reinstall --no-deps
}
$args = @("$PSScriptRoot\ai_announcer.py", "--root", $root, "--takes", $Takes, "--exaggeration", $Exaggeration, "--pace", $Pace)
if ($Voice) { $args += @("--voice", (Resolve-Path $Voice).Path) }
& $py -I @args
if ($LASTEXITCODE -ne 0) { throw "voice generation failed" }
Write-Host "Announcer ready. Start the game to hear it with the arena sound."
