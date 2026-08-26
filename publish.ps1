# ============================================================
# Callum Voice — Unreal Engine SDK Publish Script
# Packages the plugin as a distributable .zip
# ============================================================
# Unreal Engine plugins are distributed as:
#   1. Marketplace submission (via Epic Games Launcher)
#   2. Direct .zip distribution
#   3. Git repository
#
# For Marketplace: https://www.unrealengine.com/marketplace/sell
# ============================================================

param(
    [string]$Version = "",
    [switch]$DryRun
)

$ErrorActionPreference = "Stop"
$SDK_DIR = $PSScriptRoot
$PLUGIN_FILE = "$SDK_DIR\CallumVoice.uplugin"

Write-Host "============================================" -ForegroundColor Cyan
Write-Host " Callum Voice - Unreal Engine SDK Publisher" -ForegroundColor Cyan
Write-Host "============================================" -ForegroundColor Cyan
Write-Host ""

# ── Read current version ─────────────────────────────────────
$pluginJson = Get-Content $PLUGIN_FILE -Raw | ConvertFrom-Json
$currentVersion = $pluginJson.VersionName
Write-Host "Current version: $currentVersion" -ForegroundColor Yellow

if ($Version -eq "") {
    $Version = Read-Host "Enter version to package (e.g. 1.1.0)"
    if ($Version -eq "") {
        $Version = $currentVersion
        Write-Host "Using current: $currentVersion" -ForegroundColor Yellow
    }
}

Write-Host "Packaging version: $Version" -ForegroundColor Green

# ── Update version in .uplugin ───────────────────────────────
if ($Version -ne $currentVersion) {
    Write-Host "Updating version in CallumVoice.uplugin..." -ForegroundColor Yellow
    (Get-Content $PLUGIN_FILE) -replace """VersionName"": ""$currentVersion""", """VersionName"": ""$Version""" | Set-Content $PLUGIN_FILE
}

# ── Validate plugin structure ────────────────────────────────
Write-Host ""
Write-Host "Validating plugin structure..." -ForegroundColor Cyan

$requiredFiles = @(
    "CallumVoice.uplugin",
    "Source\CallumVoice\Public\VoiceClient.h",
    "Source\CallumVoice\Public\VoiceConfig.h",
    "Source\CallumVoice\Public\VoiceClientState.h",
    "Source\CallumVoice\Public\AudioEngine.h",
    "Source\CallumVoice\Private\VoiceClient.cpp",
    "Source\CallumVoice\Private\AudioEngine.cpp",
    "Source\CallumVoice\Private\CallumVoice.cpp",
    "Source\CallumVoice\CallumVoice.Build.cs",
    "README.md"
)

$allValid = $true
foreach ($file in $requiredFiles) {
    $path = Join-Path $SDK_DIR $file
    if (Test-Path $path) {
        Write-Host "  [OK] $file" -ForegroundColor Green
    } else {
        Write-Host "  [MISSING] $file" -ForegroundColor Red
        $allValid = $false
    }
}

if (-not $allValid) {
    Write-Host "[ERROR] Missing required files!" -ForegroundColor Red
    exit 1
}

# ── Package ──────────────────────────────────────────────────
$zipName = "CallumVoice-$Version.zip"
$distDir = "$SDK_DIR\dist"
if (-not (Test-Path $distDir)) {
    New-Item -ItemType Directory -Path $distDir -Force | Out-Null
}
$zipPath = Join-Path $distDir $zipName

if ($DryRun) {
    Write-Host ""
    Write-Host "[DRY RUN] Would create: $zipPath" -ForegroundColor Magenta
} else {
    Write-Host ""
    Write-Host "Creating plugin archive..." -ForegroundColor Cyan

    $tempDir = Join-Path $env:TEMP "CallumVoice-package"
    if (Test-Path $tempDir) { Remove-Item -Recurse -Force $tempDir }
    $pluginDest = Join-Path $tempDir "CallumVoice"
    New-Item -ItemType Directory -Path $pluginDest -Force | Out-Null

    Copy-Item -Path "$SDK_DIR\*" -Destination $pluginDest -Recurse -Exclude @("dist", "*.zip", ".git*")

    if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
    Compress-Archive -Path "$tempDir\*" -DestinationPath $zipPath -CompressionLevel Optimal

    Remove-Item -Recurse -Force $tempDir

    $zipSize = (Get-Item $zipPath).Length / 1KB
    Write-Host ""
    Write-Host "============================================" -ForegroundColor Green
    Write-Host " Packaged: $zipPath ($([math]::Round($zipSize)) KB)" -ForegroundColor Green
    Write-Host "============================================" -ForegroundColor Green
    Write-Host ""
    Write-Host "Distribution:" -ForegroundColor Yellow
    Write-Host "  1. Upload to GitHub Releases" -ForegroundColor Gray
    Write-Host "  2. Submit to UE Marketplace" -ForegroundColor Gray
    Write-Host "  3. Push to a Git repository" -ForegroundColor Gray
    Write-Host ""
    Write-Host "Users install by extracting to:" -ForegroundColor Yellow
    Write-Host "  <Project>/Plugins/CallumVoice/" -ForegroundColor Gray
}
