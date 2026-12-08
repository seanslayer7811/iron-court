# Downloads the whole BigSoundBank library (CC0, about 3,600 recordings by Joseph Sardin and contributors)
# as OGG into assets\sfx\library, and writes assets\sfx\library\index.tsv (id, file, title).
# Safe to re-run: files already downloaded are skipped.
param([int]$Parallel = 6)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Split-Path -Parent $PSScriptRoot
$dst = Join-Path $root "assets\sfx\library"
New-Item -ItemType Directory -Force $dst | Out-Null

$sm = (Invoke-WebRequest "https://bigsoundbank.com/sitemap_bsb.xml" -UseBasicParsing).Content
$items = [regex]::Matches($sm, '<loc>https://bigsoundbank\.com/([a-z0-9-]+)-s(\d{4,5})\.html</loc>') | ForEach-Object {
    [pscustomobject]@{ id = $_.Groups[2].Value; title = ($_.Groups[1].Value -replace '-', ' ') }
} | Sort-Object id -Unique
"$($items.Count) sounds listed"
$items | ForEach-Object { "$($_.id)`tbsb_$($_.id).ogg`t$($_.title)" } | Set-Content (Join-Path $dst "index.tsv") -Encoding utf8

$todo = $items | Where-Object { -not (Test-Path (Join-Path $dst "bsb_$($_.id).ogg")) }
"$($todo.Count) to download"
$jobs = @()
$chunks = @{}
$i = 0
foreach ($t in $todo) { $k = $i % $Parallel; if (-not $chunks[$k]) { $chunks[$k] = @() }; $chunks[$k] += $t.id; $i++ }
foreach ($k in $chunks.Keys) {
    $jobs += Start-Job -ArgumentList @($chunks[$k], $dst) -ScriptBlock {
        param($ids, $dst)
        $ProgressPreference = 'SilentlyContinue'
        $ok = 0; $fail = 0
        foreach ($id in $ids) {
            $out = Join-Path $dst "bsb_$id.ogg"
            try { Invoke-WebRequest "https://bigsoundbank.com/UPLOAD/ogg/$id.ogg" -OutFile "$out.part" -UseBasicParsing -TimeoutSec 120; Move-Item "$out.part" $out -Force; $ok++ }
            catch { if (Test-Path "$out.part") { Remove-Item "$out.part" -Force }; $fail++ }
        }
        "$ok ok, $fail failed"
    }
}
$jobs | Wait-Job | Receive-Job
$n = (Get-ChildItem $dst -Filter "bsb_*.ogg").Count
$mb = [int]((Get-ChildItem $dst -Filter "bsb_*.ogg" | Measure-Object Length -Sum).Sum / 1MB)
"library: $n files, $mb MB"
