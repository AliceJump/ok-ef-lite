param(
    [string]$SourceIcon = "D:\items\project\github_project\ok-end-field-okscript3-skin\icons\icon.png",
    [Parameter(Mandatory = $true)][string]$OutResPath,
    [Parameter(Mandatory = $true)][string]$OutObjPath,
    [Parameter(Mandatory = $true)][string]$CvtresExe
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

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

$sizes = @(16, 32, 48, 256)
$pngBlobs = New-Object System.Collections.Generic.List[byte[]]
$srcImg = [System.Drawing.Image]::FromFile($SourceIcon)
foreach ($sz in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap($sz, $sz, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $g.Clear([System.Drawing.Color]::Transparent)
    $g.DrawImage($srcImg, 0, 0, $sz, $sz)
    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $pngBlobs.Add($ms.ToArray())
    $ms.Dispose()
    $bmp.Dispose()
}
$srcImg.Dispose()

$grpMs = New-Object System.IO.MemoryStream
$grpBw = New-Object System.IO.BinaryWriter($grpMs)
$grpBw.Write([uint16]0); $grpBw.Write([uint16]1); $grpBw.Write([uint16]$sizes.Count)
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $sz = $sizes[$i]
    $blob = $pngBlobs[$i]
    $wByte = if ($sz -ge 256) { [byte]0 } else { [byte]$sz }
    $grpBw.Write($wByte); $grpBw.Write($wByte); $grpBw.Write([byte]0); $grpBw.Write([byte]0)
    $grpBw.Write([uint16]1); $grpBw.Write([uint16]32)
    $grpBw.Write([uint32]$blob.Length)
    $grpBw.Write([uint16]($i + 1))
}
$grpBw.Flush()
$grpBytes = $grpMs.ToArray()

$manifestXml = @"
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="2.4.12.0" processorArchitecture="amd64" name="AliceJump.OkEfLite" type="win32"/>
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

for ($i = 0; $i -lt $pngBlobs.Count; $i++) {
    Write-ResRecord -Writer $rw -TypeId 3 -NameId ([uint16]($i + 1)) -Data $pngBlobs[$i]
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
