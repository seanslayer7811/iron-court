# Runs the self-playing smoke test and crops the screenshots (raylib captures at 3x on 300% displays)
param([string]$Tag = "", [string]$DebugView = "", [string]$Extra = "")
$out = "C:\Users\sean\Projects\IronCourt\build-game"; $o = "C:\Users\sean\AppData\Local\Temp\claude\fb53696618c84774\3d5d5b50-63ef-43ff-aa0b-6e86c6206772\scratchpad"
Get-ChildItem "$out\shot-*.png","$out\smoke-report.txt" -ErrorAction SilentlyContinue | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Confirm:$false }
$env:IC_DEBUGVIEW = $DebugView
$p = Start-Process "$out\IronCourt.exe" -ArgumentList "--smoke-test $Extra" -WorkingDirectory $out -PassThru
if (-not $p.WaitForExit(180000)) { $p.Kill(); "TIMEOUT" }
$env:IC_DEBUGVIEW = $null
Get-Content "$out\smoke-report.txt" -ErrorAction SilentlyContinue
if (Test-Path "$out\IronCourt-crash.txt") { Get-Content "$out\IronCourt-crash.txt" }
Add-Type -AssemblyName System.Drawing
foreach ($f in Get-ChildItem $out -Filter "shot-*.png") {
  $img = [Drawing.Image]::FromFile($f.FullName); $w = [int]($img.Width / 3); $h = [int]($img.Height / 3)
  $bmp = New-Object Drawing.Bitmap 1600, 900; $g = [Drawing.Graphics]::FromImage($bmp); $g.InterpolationMode = 'HighQualityBicubic'
  $g.DrawImage($img, (New-Object Drawing.Rectangle 0, 0, 1600, 900), (New-Object Drawing.Rectangle 0, ($img.Height - $h), $w, $h), [Drawing.GraphicsUnit]::Pixel)
  $bmp.Save("$o\$Tag$($f.BaseName).jpg", [Drawing.Imaging.ImageFormat]::Jpeg); $g.Dispose(); $bmp.Dispose(); $img.Dispose()
}
