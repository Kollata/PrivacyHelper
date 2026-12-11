# Copyright (C) 2026 Kollata
# SPDX-License-Identifier: GPL-3.0-or-later
#
# install_privacyhelper.ps1
# One-click installer for PrivacyHelper.exe on any Windows PC:
#   1. Auto-elevates to Administrator if needed.
#   2. Reuses or creates a local code-signing cert ("CN=PrivacyHelper Local")
#      and trusts it in LocalMachine\Root.
#   3. Copies PrivacyHelper.exe (and PrivacyHelper.cfg if present) to
#      C:\Program Files\PrivacyHelper\.
#   4. Signs the installed PrivacyHelper.exe so uiAccess="true" works.
#   5. Creates a Desktop shortcut.

$ErrorActionPreference = "Stop"

# 1. Require Administrator privileges
$currentPrincipal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $currentPrincipal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "Requesting Administrator privileges..."
    Start-Process powershell.exe -Verb RunAs -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    exit 0
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Definition
$srcExe = Join-Path $scriptDir "PrivacyHelper.exe"
$srcCfg = Join-Path $scriptDir "PrivacyHelper.cfg"

if (-not (Test-Path $srcExe)) {
    Write-Host "[ERROR] PrivacyHelper.exe not found in: $scriptDir" -ForegroundColor Red
    Read-Host "Press Enter to exit"
    exit 1
}

# 2. Reuse existing cert or create a new self-signed code-signing cert
$certSubject = "CN=PrivacyHelper Local"
$cert = Get-ChildItem -Path "Cert:\LocalMachine\My" |
    Where-Object { $_.Subject -eq $certSubject -and $_.NotAfter -gt (Get-Date).AddDays(7) } |
    Select-Object -First 1

if (-not $cert) {
    Write-Host "Creating self-signed code-signing certificate..."
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $certSubject `
        -CertStoreLocation "Cert:\LocalMachine\My" `
        -NotAfter (Get-Date).AddYears(10)
} else {
    Write-Host "Reusing existing certificate: $($cert.Thumbprint)"
}

# Ensure the certificate is in LocalMachine\Root
$rootCert = Get-ChildItem -Path "Cert:\LocalMachine\Root" |
    Where-Object { $_.Thumbprint -eq $cert.Thumbprint } |
    Select-Object -First 1

if (-not $rootCert) {
    Write-Host "Installing certificate into Trusted Root Certification Authorities..."
    $cerPath = Join-Path $env:TEMP "PrivacyHelper_Local.cer"
    Export-Certificate -Cert $cert -FilePath $cerPath | Out-Null
    Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
    Remove-Item $cerPath -Force -ErrorAction SilentlyContinue
}

# 3. Copy files to C:\Program Files\PrivacyHelper
$installDir = Join-Path $env:ProgramFiles "PrivacyHelper"
New-Item -ItemType Directory -Force -Path $installDir | Out-Null

$dstExe = Join-Path $installDir "PrivacyHelper.exe"
Copy-Item -Path $srcExe -Destination $dstExe -Force

if (Test-Path $srcCfg) {
    Copy-Item -Path $srcCfg -Destination (Join-Path $installDir "PrivacyHelper.cfg") -Force
}

# 4. Sign PrivacyHelper.exe
Write-Host "Signing $dstExe..."
$sig = Set-AuthenticodeSignature -FilePath $dstExe -Certificate $cert
if ($sig.Status -ne "Valid") {
    Write-Host "[WARNING] Signature status: $($sig.Status) - $($sig.StatusMessage)" -ForegroundColor Yellow
} else {
    Write-Host "Signature valid." -ForegroundColor Green
}

# 5. Create Desktop shortcut
$desktop = [Environment]::GetFolderPath("Desktop")
$lnkPath = Join-Path $desktop "PrivacyHelper.lnk"
$wsh = New-Object -ComObject WScript.Shell
$shortcut = $wsh.CreateShortcut($lnkPath)
$shortcut.TargetPath = $dstExe
$shortcut.WorkingDirectory = $installDir
$shortcut.Description = "Remote Desktop Privacy Screen"
$shortcut.Save()

Write-Host ""
Write-Host "Installation complete!" -ForegroundColor Green
Write-Host "Installed to: $dstExe"
Write-Host "Shortcut created on Desktop: $lnkPath"
Read-Host "Press Enter to exit"
