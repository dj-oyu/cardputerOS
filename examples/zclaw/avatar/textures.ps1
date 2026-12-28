# Pack original atlas regions as little-endian RGB565. One source pixel per texel.
param([string]$Boards = "build/avatars")
Add-Type -AssemblyName System.Drawing
$dest = Join-Path $PSScriptRoot "textures"
New-Item -ItemType Directory -Force -Path $dest | Out-Null
function Export-AvatarTexture($id,$board,$x,$y) {
    $file = Resolve-Path (Join-Path $Boards ($board+".png"))
    $atlas = [System.Drawing.Bitmap]::new($file.Path)
    try {
        $bounds = [System.Drawing.Rectangle]::new($x,$y,800,440)
        $bits = $atlas.LockBits($bounds,[System.Drawing.Imaging.ImageLockMode]::ReadOnly,[System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $row = [byte[]]::new(3200)
        $words = [uint16[]]::new(800*440)
        for ($j=0; $j -lt 440; $j++) {
            [Runtime.InteropServices.Marshal]::Copy([IntPtr]::Add($bits.Scan0,$j*$bits.Stride),$row,0,3200)
            for ($i=0; $i -lt 800; $i++) {
                $p = $i*4
                $words[$j*800+$i] = (([int]$row[$p+2] -band 248) -shl 8) -bor (([int]$row[$p+1] -band 252) -shl 3) -bor ($row[$p] -shr 3)
            }
        }
        $atlas.UnlockBits($bits)
        $bytes = [byte[]]::new(704000)
        [Buffer]::BlockCopy($words,0,$bytes,0,$bytes.Length)
        [IO.File]::WriteAllBytes((Join-Path $dest "$id.rgb565"),$bytes)
    } finally { $atlas.Dispose() }
}
Export-AvatarTexture avatar_fox A 853 19
Export-AvatarTexture avatar_jelly A 21 481
Export-AvatarTexture avatar_sora B 20 16
Export-AvatarTexture avatar_rabbit B 20 486
Export-AvatarTexture avatar_denjiro C 18 16
Export-AvatarTexture avatar_bon C 852 484
