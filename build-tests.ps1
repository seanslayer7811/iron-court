# Builds and runs the test suites (SimTest, FxTest, EnvTest, AcousticsTest, AudioTest) into build-test\. Run from anywhere.
param([string[]]$Only = @("SimTest", "FxTest", "EnvTest", "AcousticsTest", "AudioTest"), [switch]$NoRun)
$vc = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
$root = "C:\Users\sean\Projects\IronCourt"; $out = "$root\build-test"
New-Item -ItemType Directory -Force $out | Out-Null
Push-Location "$root\game"
$common = "FightFx.cpp Motion.cpp Environment.cpp Anatomy.cpp Sim.cpp Cpu.cpp Audio.cpp Acoustics.cpp"
$jolt = "`"$root\jolt\build-mt\Release\Jolt.lib`" ole32.lib winmm.lib user32.lib advapi32.lib"
foreach ($t in $Only) {
  cmd /c "`"$vc`" >nul && cl /nologo /std:c++17 /O2 /EHsc /W3 /MT /arch:AVX2 /fp:precise /D_CRT_SECURE_NO_WARNINGS /I`"$root\jolt`" /Fe:`"$out\$t.exe`" /Fo:`"$out\\`" tests\$t.cpp $common $jolt" 2>&1 | Where-Object { $_ -match 'error|LNK|warning C4(244|267|305)' -and $_ -notmatch 'C4244|C4267|C4305' } | Select-Object -First 30
  "$t build exit: $LASTEXITCODE"
  if (-not $NoRun -and $LASTEXITCODE -eq 0) { & "$out\$t.exe"; "$t exit: $LASTEXITCODE" }
}
Pop-Location
