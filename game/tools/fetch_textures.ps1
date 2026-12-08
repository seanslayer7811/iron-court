# Downloads 4K scanned PBR materials (CC0, Poly Haven) for every floor surface into assets\textures\<surface>\
#   diff = colour (sRGB jpg), nor_dx = DirectX normal map, arm = AO/Roughness/Metalness packed, disp = 16-bit height (png)
# Run again with -Resolution 8k for even more detail (about 4x the disk space).
param([string]$Resolution = "4k")
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$root = Split-Path $PSScriptRoot -Parent
$dest = Join-Path $root "assets\textures"
$ua = "IronCourtAssetFetch/1.0"

# surface -> Poly Haven asset id
$materials = [ordered]@{
    grass  = "leafy_grass"
    dirt   = "forrest_ground_01"
    gravel = "gravel_stones"
    stone  = "cobblestone_floor_001"
    metal  = "metal_plate"
    wood   = "weathered_brown_planks"
    sand   = "coast_sand_01"
    snow   = "snow_02"
    mud    = "brown_mud_02"
    tile   = "floor_tiles_06"
    water  = "river_small_rocks"        # riverbed seen through the water shader
    wall   = "castle_wall_slates"       # stage back wall
}
$maps = @( @("Diffuse", "jpg", "diff"), @("nor_dx", "jpg", "nor_dx"), @("arm", "jpg", "arm"), @("Displacement", "png", "disp") )

$log = @()
foreach ($surface in $materials.Keys) {
    $id = $materials[$surface]
    $dir = Join-Path $dest $surface
    New-Item -ItemType Directory -Force $dir | Out-Null
    try { $files = Invoke-RestMethod "https://api.polyhaven.com/files/$id" -UserAgent $ua }
    catch { Write-Host "$surface : $id not found ($($_.Exception.Message))"; continue }
    foreach ($m in $maps) {
        $entry = $files.($m[0]).$Resolution.($m[1])
        if (-not $entry) { Write-Host "$surface : no $($m[0]) $Resolution"; continue }
        $file = Join-Path $dir "$($m[2]).$($m[1])"
        if ((Test-Path $file) -and (Get-Item $file).Length -eq $entry.size) { continue }
        Invoke-WebRequest $entry.url -OutFile $file -UserAgent $ua -UseBasicParsing
        if ((Get-Item $file).Length -ne $entry.size) { throw "size mismatch for $file" }
        $h = (Get-FileHash $file -Algorithm MD5).Hash.ToLower()
        if ($entry.md5 -and $h -ne $entry.md5) { throw "checksum mismatch for $file" }
    }
    $log += "$surface = $id  (https://polyhaven.com/a/$id, CC0)"
    Write-Host "$surface <- $id"
}
$log | Set-Content (Join-Path $dest "SOURCES.txt") -Encoding UTF8
$total = (Get-ChildItem $dest -Recurse -File | Measure-Object Length -Sum).Sum
Write-Host ("Done: {0:N0} MB in {1}" -f ($total / 1MB), $dest)
