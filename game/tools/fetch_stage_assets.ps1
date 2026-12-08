# (The film-quality pine, fir and jacaranda models - 0.2 to 0.9 GB each - are too heavy for real time;
# those trees are generated procedurally in app\ViewStages.cpp.)
# Downloads the CC0 models (glTF, 1k textures) and 2k surface textures from Poly Haven used by the
# beach, temple and cliff-top stages into assets\stages. Safe to re-run: existing files are skipped.
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Split-Path -Parent $PSScriptRoot
$dst = Join-Path $root "assets\stages"
$models = @(
    # beach
    "coastal_cliff_01", "coastal_cliff_02", "coast_rocks_01", "coast_rocks_03", "coast_land_rocks_02", "sand_rocks_small_01",
    "modular_wooden_pier", "dutch_ship_large_01", "dutch_ship_medium", "ship_pinnace", "lateral_sea_marker", "ocean_buoy",
    "wooden_barrels_01", "wooden_crate_01", "wooden_lantern_01", "lambis_shell", "grass_bermuda_01",
    # temple
    "brass_diya_lantern", "brass_vase_03", "ceramic_vase_02", "katana_stand_01", "wooden_bucket_01",
    "lantern_chandelier_01", "chinese_tea_table", "tea_set_01", "shrub_01", "shrub_02", "shrub_03", "boulder_01", "rock_moss_set_01",
    # cliff top
    "mountainside", "rock_face_01", "rock_face_02", "rock_moss_set_02", "rock_07", "rock_09", "stone_01", 
    "grass_medium_01", "grass_medium_02", "shrub_04", "dead_tree_trunk", "tree_stump_01", "namaqualand_cliff_01"
)
$textures = @("coast_sand_01", "damp_beach_sand", "seaside_rock", "japanese_stone_wall", "hinoki_planks", "lacquered_cherry_wood",
              "red_plaster_weathered", "ceramic_roof_01", "granite_tile_02", "stone_tiles_02", "cliff_side", "rock_face",
              "leafy_grass", "rocky_terrain_02", "sparse_grass", "white_sandstone_blocks_02")
function Get-File($url, $path) {
    if (Test-Path $path) { return }
    New-Item -ItemType Directory -Force (Split-Path -Parent $path) | Out-Null
    for ($try = 0; $try -lt 3; $try++) {
        try { Invoke-WebRequest $url -OutFile "$path.part" -UseBasicParsing -TimeoutSec 300; Move-Item "$path.part" $path -Force; return }
        catch { Start-Sleep -Seconds 2 }
    }
    "FAILED $url"
}
foreach ($m in $models) {
    try {
        $f = Invoke-RestMethod "https://api.polyhaven.com/files/$m"
        $g = $f.gltf.'1k'.gltf
        Get-File $g.url (Join-Path $dst "models\$m\$m.gltf")
        foreach ($inc in $g.include.PSObject.Properties) { Get-File $inc.Value.url (Join-Path $dst "models\$m\$($inc.Name)") }
        "model $m"
    } catch { "FAILED model $m : $($_.Exception.Message)" }
}
foreach ($t in $textures) {
    try {
        $f = Invoke-RestMethod "https://api.polyhaven.com/files/$t"
        Get-File $f.Diffuse.'2k'.jpg.url (Join-Path $dst "textures\$t\diff.jpg")
        Get-File $f.nor_dx.'2k'.jpg.url (Join-Path $dst "textures\$t\nor_dx.jpg")
        Get-File $f.arm.'2k'.jpg.url (Join-Path $dst "textures\$t\arm.jpg")
        "texture $t"
    } catch { "FAILED texture $t : $($_.Exception.Message)" }
}
$mb = [int]((Get-ChildItem $dst -Recurse -File | Measure-Object Length -Sum).Sum / 1MB)
"stage assets: $mb MB"
# the scanned rocks and cliffs are 0.5-1.3 million triangles: reduce them for real time
python -I (Join-Path $PSScriptRoot "decimate_models.py") (Join-Path $dst "models") 110000
