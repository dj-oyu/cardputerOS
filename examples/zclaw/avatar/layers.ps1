# Pack isolated sprites into the Canvas runtime format. Source PNGs stay intact.
param([switch]$CampOnly)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$dir = Join-Path $PSScriptRoot layers
New-Item -ItemType Directory -Force $dir | Out-Null
function Write-Layer($name,$x,$y,$w,$h,$width,$height) {
    $format = [System.Drawing.Imaging.PixelFormat]::Format32bppPArgb
    $sprite = [System.Drawing.Bitmap]::new($width,$height,$format)
    $graphics = [System.Drawing.Graphics]::FromImage($sprite)
    try {
        $graphics.InterpolationMode = 'HighQualityBicubic'
        $graphics.PixelOffsetMode = 'Half'
        $bounds = [System.Drawing.Rectangle]::new(0,0,$width,$height)
        $graphics.DrawImage($atlas,$bounds,$x,$y,$w,$h,[System.Drawing.GraphicsUnit]::Pixel)
        $bits = $sprite.LockBits($bounds,'ReadOnly',$format)
        $data = [byte[]]::new(4+$width*$height*4)
        [BitConverter]::GetBytes([int]($width+65536*$height)).CopyTo($data,0)
        [Runtime.InteropServices.Marshal]::Copy($bits.Scan0,$data,4,$data.Length-4)
        $sprite.UnlockBits($bits)
        [IO.File]::WriteAllBytes((Join-Path $dir "$name.spr"),$data)
    } finally { $graphics.Dispose(); $sprite.Dispose() }
}
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/avatar_bon-parts.png))
try {
    Write-Layer campRidge 5 75 1244 200 256 50
    Write-Layer campPines 5 369 1244 218 264 38
    Write-Layer campCabin 56 677 414 297 81 57
    Write-Layer campFir 562 653 239 320 52 69
    Write-Layer campLogs 920 821 264 150 48 27
    Write-Layer campGround 6 1060 1195 184 272 38
} finally { $atlas.Dispose() }
if($CampOnly){return}
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/Sora-parts.png))
try {
    Write-Layer miniFace 30 51 331 277 56 47
    Write-Layer miniLaugh 381 51 332 277 56 47
    Write-Layer miniSleep 735 51 333 277 56 47
    Write-Layer miniFocus 1084 51 336 277 56 47
    Write-Layer miniWink 1090 738 344 277 56 47
    Write-Layer miniCoat 66 433 260 220 34 29
    Write-Layer miniSleeve 480 419 122 179 17 25
    Write-Layer miniHand 496 578 101 95 14 13
    Write-Layer miniLeg 819 411 144 260 20 36
    Write-Layer miniBent 1120 438 259 184 36 26
    Write-Layer miniSit 23 820 335 174 46 24
    Write-Layer miniLaptop 380 790 313 197 48 30
    Write-Layer miniDock 734 843 336 114 78 26
} finally { $atlas.Dispose() }
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/pilot.png))
try {
    Write-Layer back 20 28 420 368 176 154
    Write-Layer bangs 813 68 423 284 168 113
    Write-Layer goggles 25 534 420 170 128 52
    Write-Layer phone 525 435 240 366 64 98
    Write-Layer jacket 20 869 427 346 156 126
    Write-Layer eye 491 895 305 248 42 34
    Write-Layer smile 917 957 216 184 27 23
} finally { $atlas.Dispose() }
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/avatar_sora-lock.png))
try {
    Write-Layer lock 393 265 399 812 49 83
} finally { $atlas.Dispose() }
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/avatar_sora-temple-root.png))
try {
    Write-Layer temple 120 200 610 1634 32 88
} finally { $atlas.Dispose() }
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/avatar_sora-skin.png))
try {
    # Keep the original face pivot and layer size for all existing rig poses.
    Write-Layer skin 126 26 990 1228 109 127
} finally { $atlas.Dispose() }
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/mascots.png))
try {
    Write-Layer fox 48 57 444 348 136 107
    Write-Layer ear 568 80 225 304 55 74
    Write-Layer paw 925 164 215 180 44 37
    Write-Layer dome 39 485 451 301 128 85
    Write-Layer tentacle 577 460 159 356 25 56
    Write-Layer flame 848 466 335 351 83 87
    Write-Layer floppy 501 896 279 275 82 81
    Write-Layer shirt 854 946 317 226 84 60
} finally { $atlas.Dispose() }
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/scenes.png))
try {
    Write-Layer avatar_sora 4 4 679 364 304 154
    Write-Layer avatar_fox 691 4 678 363 304 154
    Write-Layer avatar_jelly 4 375 679 353 304 154
    Write-Layer avatar_rabbit 691 376 678 352 304 154
    Write-Layer avatar_denjiro 4 737 679 404 304 154
    Write-Layer avatar_bon 691 737 678 404 304 154
} finally { $atlas.Dispose() }
