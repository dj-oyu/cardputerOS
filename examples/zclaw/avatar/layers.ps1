# Pack isolated sprites into the Canvas runtime format. Source PNGs stay intact.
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
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/B1-lock.png))
try {
    Write-Layer lock 393 265 399 812 49 83
} finally { $atlas.Dispose() }
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/B1-temple-root.png))
try {
    Write-Layer temple 120 200 610 1634 32 88
} finally { $atlas.Dispose() }
$atlas=[System.Drawing.Bitmap]::new((Join-Path $PSScriptRoot art/B1-skin.png))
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
    Write-Layer B1 4 4 679 364 304 154
    Write-Layer A2 691 4 678 363 304 154
    Write-Layer A3 4 375 679 353 304 154
    Write-Layer B3 691 376 678 352 304 154
    Write-Layer C1 4 737 679 404 304 154
    Write-Layer C4 691 737 678 404 304 154
} finally { $atlas.Dispose() }
