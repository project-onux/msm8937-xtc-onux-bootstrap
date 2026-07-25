$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$rootfsDir = Join-Path $repoRoot "minirootfs"
$srcDir = Join-Path $repoRoot "minirootfs-src"
$outDir = Join-Path $repoRoot "out"
$busyboxSrc = Join-Path $repoRoot "prebuilt\busybox-armv7-static"
$busyboxDst = Join-Path $rootfsDir "system\bin\busybox"
$getpropSrc = Join-Path $repoRoot "prebuilt\getprop"
$getpropDst = Join-Path $rootfsDir "system\bin\getprop"
$setpropSrc = Join-Path $repoRoot "prebuilt\setprop"
$setpropDst = Join-Path $rootfsDir "system\bin\setprop"
$resetpropSrc = Join-Path $repoRoot "prebuilt\resetprop"
$resetpropDst = Join-Path $rootfsDir "system\bin\resetprop"
$adbdSrc = Join-Path $repoRoot "prebuilt\ramdisk\sbin\adbd"
$adbdDst = Join-Path $rootfsDir "system\bin\adbd"
$ueventdSrc = Join-Path $repoRoot "prebuilt\ueventd"
$ueventdDst = Join-Path $rootfsDir "system\bin\ueventd"
$ueventdRcSrc = Join-Path $repoRoot "prebuilt\ramdisk\ueventd.rc"
$ueventdRcDst = Join-Path $rootfsDir "ueventd.rc"
$cpioPath = Join-Path $outDir "minirootfs-z8a-armv7.cpio"
$gzipPath = "$cpioPath.gz"

function Write-HexField {
    param(
        [System.IO.BinaryWriter]$Writer,
        [UInt32]$Value
    )
    $bytes = [System.Text.Encoding]::ASCII.GetBytes($Value.ToString("x8"))
    $Writer.Write($bytes)
}

function Write-Ascii {
    param(
        [System.IO.BinaryWriter]$Writer,
        [string]$Text
    )
    $Writer.Write([System.Text.Encoding]::ASCII.GetBytes($Text))
}

function Get-Mode {
    param(
        [System.IO.FileSystemInfo]$Item,
        [string]$RelativePath,
        [bool]$IsSymlink = $false
    )

    if ($IsSymlink) { return 0xA1FF }
    if ($Item.PSIsContainer) { return 0x41ED }
    if ($RelativePath -eq "init" -or $RelativePath -like "system/bin/*" -or $RelativePath -like "service.d/*") { return 0x81ED }
    return 0x81A4
}

function Add-Padding {
    param(
        [System.IO.BinaryWriter]$Writer,
        [int]$Count
    )

    if ($Count -gt 0) {
        $Writer.Write((New-Object byte[] $Count))
    }
}

function Write-NewcEntry {
    param(
        [System.IO.BinaryWriter]$Writer,
        [string]$Name,
        [UInt32]$Mode,
        [byte[]]$Data,
        [UInt32]$NLink = 1
    )

    $nameBytes = [System.Text.Encoding]::ASCII.GetBytes($Name)
    $nameSize = [UInt32]($nameBytes.Length + 1)
    $fileSize = [UInt32]$Data.Length
    $mtime = [UInt32][DateTimeOffset]::UtcNow.ToUnixTimeSeconds()

    Write-Ascii $Writer "070701"
    Write-HexField $Writer 0
    Write-HexField $Writer $Mode
    Write-HexField $Writer 0
    Write-HexField $Writer 0
    Write-HexField $Writer $NLink
    Write-HexField $Writer $mtime
    Write-HexField $Writer $fileSize
    Write-HexField $Writer 0
    Write-HexField $Writer 0
    Write-HexField $Writer 0
    Write-HexField $Writer 0
    Write-HexField $Writer $nameSize
    Write-HexField $Writer 0
    $Writer.Write($nameBytes)
    $Writer.Write([byte]0)
    Add-Padding $Writer ((4 - (($Writer.BaseStream.Position) % 4)) % 4)
    if ($fileSize -gt 0) {
        $Writer.Write($Data)
    }
    Add-Padding $Writer ((4 - (($Writer.BaseStream.Position) % 4)) % 4)
}

function New-SymlinkEntry {
    param(
        [string]$Name,
        [string]$Target
    )

    [PSCustomObject]@{
        Name = $Name
        Target = $Target
    }
}

New-Item -ItemType Directory -Force -Path $outDir | Out-Null
if (Test-Path (Join-Path $rootfsDir "bin")) { Remove-Item -Recurse -Force (Join-Path $rootfsDir "bin") }
New-Item -ItemType Directory -Force -Path (Join-Path $rootfsDir "system") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $rootfsDir "system\\bin") | Out-Null
$legacySbinFiles = @("busybox","getprop","setprop","resetprop","adbd","ueventd","su")
foreach ($legacyName in $legacySbinFiles) {
    $legacyPath = Join-Path $rootfsDir ("sbin\" + $legacyName)
    if (Test-Path $legacyPath) { Remove-Item -Force $legacyPath }
}
Copy-Item -Force $busyboxSrc $busyboxDst
Copy-Item -Force $getpropSrc $getpropDst
Copy-Item -Force $setpropSrc $setpropDst
Copy-Item -Force $resetpropSrc $resetpropDst
Copy-Item -Force $adbdSrc $adbdDst
Copy-Item -Force $ueventdSrc $ueventdDst
Copy-Item -Force $ueventdRcSrc $ueventdRcDst

if (Test-Path $cpioPath) { Remove-Item -Force $cpioPath }
if (Test-Path $gzipPath) { Remove-Item -Force $gzipPath }

$items = Get-ChildItem -LiteralPath $rootfsDir -Recurse -Force | Sort-Object FullName
$symlinkEntries = @(
    (New-SymlinkEntry -Name "system/bin/sh" -Target "busybox")
)

$stream = [System.IO.File]::Open($cpioPath, [System.IO.FileMode]::CreateNew)
try {
    $writer = New-Object System.IO.BinaryWriter($stream)

    Write-NewcEntry -Writer $writer -Name "." -Mode 0x41ED -Data ([byte[]]@())

    foreach ($item in $items) {
        $relative = $item.FullName.Substring($rootfsDir.Length + 1).Replace("\", "/")
        $data = if ($item.PSIsContainer) { [byte[]]@() } else { [System.IO.File]::ReadAllBytes($item.FullName) }
        $mode = Get-Mode -Item $item -RelativePath $relative
        Write-NewcEntry -Writer $writer -Name $relative -Mode $mode -Data $data
    }

    foreach ($entry in $symlinkEntries) {
        $mode = Get-Mode -Item $null -RelativePath $entry.Name -IsSymlink $true
        $data = [System.Text.Encoding]::ASCII.GetBytes($entry.Target)
        Write-NewcEntry -Writer $writer -Name $entry.Name -Mode $mode -Data $data
    }

    Write-NewcEntry -Writer $writer -Name "TRAILER!!!" -Mode 0 -Data ([byte[]]@())
    $writer.Flush()
}
finally {
    $stream.Dispose()
}

if (Test-Path $gzipPath) { Remove-Item -Force $gzipPath }
$input = [System.IO.File]::OpenRead($cpioPath)
$output = [System.IO.File]::Create($gzipPath)
try {
    $gzip = New-Object System.IO.Compression.GzipStream($output, [System.IO.Compression.CompressionLevel]::Optimal)
    try {
        $input.CopyTo($gzip)
    }
    finally {
        $gzip.Dispose()
    }
}
finally {
    $input.Dispose()
    $output.Dispose()
}

Write-Host "Built $cpioPath"
Write-Host "Built $gzipPath"
