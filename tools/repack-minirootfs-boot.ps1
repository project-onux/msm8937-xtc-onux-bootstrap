$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$workDir = Join-Path $repoRoot "out\boot-repack-work"
$outDir = Join-Path $repoRoot "out"
$bootImg = Join-Path $repoRoot "prebuilt\boot.img"
$ramdiskCpio = Join-Path $outDir "minirootfs-z8a-armv7.cpio"
$newBoot = Join-Path $outDir "new-boot.img"

if (-not (Test-Path $ramdiskCpio)) {
    throw "Missing $ramdiskCpio. Run tools\build-minirootfs.ps1 first."
}

if (Test-Path $workDir) {
    Remove-Item -Recurse -Force $workDir
}

New-Item -ItemType Directory -Force -Path $workDir | Out-Null
Copy-Item -Force $bootImg (Join-Path $workDir "boot.img")

$magiskbootCmd = Get-Command magiskboot.exe -ErrorAction SilentlyContinue
if (-not $magiskbootCmd) {
    $magiskbootCmd = Get-Command magiskboot -ErrorAction Stop
}

Push-Location $workDir
try {
    & $magiskbootCmd.Source unpack -h .\boot.img | Out-Host
    Copy-Item -Force $ramdiskCpio .\ramdisk.cpio
    & $magiskbootCmd.Source repack .\boot.img $newBoot | Out-Host
}
finally {
    Pop-Location
}

Write-Host "Built $newBoot"
