# Builds IronCourt.exe (static, windowed) into build-game\
$vc = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
$root = "C:\Users\sean\Projects\IronCourt"; $out = "$root\build-game"
New-Item -ItemType Directory -Force $out | Out-Null
Push-Location "$root\game"
$src = "app\App.cpp app\View.cpp app\ViewStages.cpp Sim.cpp Cpu.cpp Audio.cpp Acoustics.cpp Speech.cpp FightFx.cpp Environment.cpp Anatomy.cpp Motion.cpp CrashLog.cpp"
$libs = "`"$root\raylib\build-mt\raylib\Release\raylib.lib`" `"$root\jolt\build-mt\Release\Jolt.lib`" opengl32.lib gdi32.lib winmm.lib user32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib dbghelp.lib"
cmd /c "`"$vc`" >nul && cl /nologo /std:c++17 /O2 /Zi /EHsc /W3 /MT /arch:AVX2 /fp:precise /Zc:__cplusplus /D_CRT_SECURE_NO_WARNINGS /I`"$root\raylib\src`" /I`"$root\jolt`" /Fe:`"$out\IronCourt.exe`" /Fo:`"$out\\`" /Fd:`"$out\\`" $src $libs /link /DEBUG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup" 2>&1 | Where-Object { $_ -match 'error|LNK' } | Select-Object -First 30
"build exit: $LASTEXITCODE"
Pop-Location
