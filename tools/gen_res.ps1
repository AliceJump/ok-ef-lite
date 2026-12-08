param(
    [string]$SourceIcon = "",
    [string]$IcoPath = "",
    [Parameter(Mandatory = $true)][string]$OutResPath,
    [Parameter(Mandatory = $true)][string]$OutObjPath,
    [Parameter(Mandatory = $true)][string]$CvtresExe
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if (-not $IcoPath) {
    $IcoPath = Join-Path $RepoRoot "res\okef.ico"
}

function Write-ResRecord {
    param(
        [System.IO.BinaryWriter]$Writer,
        [uint16]$TypeId,
        [uint16]$NameId,
        [byte[]]$Data
    )
    $dataSize = [uint32]$Data.Length
    $headerSize = [uint32]32
    $Writer.Write($dataSize)
    $Writer.Write($headerSize)
    $Writer.Write([uint16]0xFFFF); $Writer.Write($TypeId)
    $Writer.Write([uint16]0xFFFF); $Writer.Write($NameId)
    $Writer.Write([uint32]0)
    $Writer.Write([uint16]0x1030)
    $Writer.Write([uint16]0x0409)
    $Writer.Write([uint32]0)
    $Writer.Write([uint32]0)
    $Writer.Write($Data)
    $pad = (4 - ($Data.Length % 4)) % 4
    for ($i = 0; $i -lt $pad; $i++) { $Writer.Write([byte]0) }
}

$iconEntries = New-Object System.Collections.Generic.List[PSObject]

if ($SourceIcon -and (Test-Path $SourceIcon)) {
    Add-Type -AssemblyName System.Drawing
    $srcImg = [System.Drawing.Image]::FromFile($SourceIcon)
    foreach ($sz in @(16, 32, 48, 256)) {
        $bmp = New-Object System.Drawing.Bitmap($sz, $sz, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
        $g.Clear([System.Drawing.Color]::Transparent)
        $g.DrawImage($srcImg, 0, 0, $sz, $sz)
        $g.Dispose()
        $ms = New-Object System.IO.MemoryStream
        $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
        $wByte = if ($sz -ge 256) { [byte]0 } else { [byte]$sz }
        $iconEntries.Add([PSCustomObject]@{
            Width = $wByte; Height = $wByte; ColorCount = [byte]0; Reserved = [byte]0
            Planes = [uint16]1; BitCount = [uint16]32; Blob = $ms.ToArray()
        })
        $ms.Dispose()
        $bmp.Dispose()
    }
    $srcImg.Dispose()
} elseif (Test-Path $IcoPath) {
    $icoBytes = [System.IO.File]::ReadAllBytes($IcoPath)
    if ($icoBytes.Length -lt 22) { throw "Invalid ICO file: $IcoPath" }
    $icoType  = [System.BitConverter]::ToUInt16($icoBytes, 2)
    $icoCount = [System.BitConverter]::ToUInt16($icoBytes, 4)
    if ($icoType -ne 1 -or $icoCount -lt 1) { throw "Invalid ICO header in $IcoPath" }
    for ($i = 0; $i -lt $icoCount; $i++) {
        $entOff = 6 + ($i * 16)
        $wByte  = $icoBytes[$entOff]
        $hByte  = $icoBytes[$entOff + 1]
        $cCount = $icoBytes[$entOff + 2]
        $resv   = $icoBytes[$entOff + 3]
        $planes = [System.BitConverter]::ToUInt16($icoBytes, $entOff + 4)
        $bpp    = [System.BitConverter]::ToUInt16($icoBytes, $entOff + 6)
        $szRes  = [System.BitConverter]::ToUInt32($icoBytes, $entOff + 8)
        $imgOff = [System.BitConverter]::ToUInt32($icoBytes, $entOff + 12)
        if (($imgOff + $szRes) -gt $icoBytes.Length) { throw "Corrupt ICO slice in $IcoPath" }
        $slice = New-Object byte[] $szRes
        [System.Array]::Copy($icoBytes, [int]$imgOff, $slice, 0, [int]$szRes)
        $iconEntries.Add([PSCustomObject]@{
            Width = $wByte; Height = $hByte; ColorCount = $cCount; Reserved = $resv
            Planes = if ($planes -gt 0) { $planes } else { [uint16]1 }
            BitCount = if ($bpp -gt 0) { $bpp } else { [uint16]32 }
            Blob = $slice
        })
    }
} else {
    throw "Neither SourceIcon nor res\okef.ico was found."
}

$grpMs = New-Object System.IO.MemoryStream
$grpBw = New-Object System.IO.BinaryWriter($grpMs)
$grpBw.Write([uint16]0); $grpBw.Write([uint16]1); $grpBw.Write([uint16]$iconEntries.Count)
for ($i = 0; $i -lt $iconEntries.Count; $i++) {
    $ent = $iconEntries[$i]
    $grpBw.Write([byte]$ent.Width); $grpBw.Write([byte]$ent.Height)
    $grpBw.Write([byte]$ent.ColorCount); $grpBw.Write([byte]$ent.Reserved)
    $grpBw.Write([uint16]$ent.Planes); $grpBw.Write([uint16]$ent.BitCount)
    $grpBw.Write([uint32]$ent.Blob.Length)
    $grpBw.Write([uint16]($i + 1))
}
$grpBw.Flush()
$grpBytes = $grpMs.ToArray()

$manifestXml = @"
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="0.3.0.0" processorArchitecture="amd64" name="AliceJump.OkEfLite" type="win32"/>
  <dependency>
    <dependentAssembly>
      <assemblyIdentity type="win32" name="Microsoft.Windows.Common-Controls" version="6.0.0.0" processorArchitecture="*" publicKeyToken="6595b64144ccf1df" language="*"/>
    </dependentAssembly>
  </dependency>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>
      <activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>
    </windowsSettings>
  </application>
</assembly>
"@
$manifestBytes = [System.Text.Encoding]::UTF8.GetBytes($manifestXml)

New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutResPath) | Out-Null
$fs = [System.IO.File]::Open($OutResPath, [System.IO.FileMode]::Create)
$rw = New-Object System.IO.BinaryWriter($fs)

# Empty 32-byte leading RES header record
$rw.Write([uint32]0); $rw.Write([uint32]32)
$rw.Write([uint16]0xFFFF); $rw.Write([uint16]0)
$rw.Write([uint16]0xFFFF); $rw.Write([uint16]0)
$rw.Write([uint32]0); $rw.Write([uint16]0); $rw.Write([uint16]0)
$rw.Write([uint32]0); $rw.Write([uint32]0)

for ($i = 0; $i -lt $iconEntries.Count; $i++) {
    Write-ResRecord -Writer $rw -TypeId 3 -NameId ([uint16]($i + 1)) -Data $iconEntries[$i].Blob
}
# Group Icon ID 101 (matching LoadIconW(hinst, MAKEINTRESOURCEW(101)))
Write-ResRecord -Writer $rw -TypeId 14 -NameId 101 -Data $grpBytes
Write-ResRecord -Writer $rw -TypeId 24 -NameId 1 -Data $manifestBytes

$rw.Flush()
$fs.Close()

& $CvtresExe /NOLOGO /MACHINE:X64 "/OUT:$OutObjPath" "$OutResPath"
if ($LASTEXITCODE -ne 0) {
    throw "cvtres.exe failed with exit code $LASTEXITCODE"
}
