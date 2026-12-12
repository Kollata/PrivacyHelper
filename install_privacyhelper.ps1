# install_privacyhelper.ps1 (v2.2)
# Signs PrivacyHelper.exe with a local certificate, installs it to
# C:\Program Files\PrivacyHelper\ and creates a Desktop shortcut.

$ErrorActionPreference = "Stop"

# Stay open on any error so the message can be read.
trap { Write-Host "[ERROR] $_" -ForegroundColor Red; Read-Host "Press Enter to exit"; exit 1 }

# 1. Require Administrator privileges
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Start-Process powershell.exe -Verb RunAs -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    exit 0
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Definition
$srcExe = Join-Path $scriptDir "PrivacyHelper.exe"
$srcCfg = Join-Path $scriptDir "PrivacyHelper.cfg"
if (-not (Test-Path $srcExe)) { throw "PrivacyHelper.exe not found in: $scriptDir" }

# A running copy locks the exe. Do not kill it: that would leave the cursor hidden.
if (Get-Process -Name "PrivacyHelper" -ErrorAction SilentlyContinue) {
    throw "PrivacyHelper is running. Press Ctrl+Alt+F12 to exit it, then run this script again."
}

# 2. Reuse or create the code-signing certificate
$certSubject = "CN=PrivacyHelper Local"
$cert = Get-ChildItem "Cert:\LocalMachine\My" |
    Where-Object { $_.Subject -eq $certSubject -and $_.NotAfter -gt (Get-Date).AddDays(7) } |
    Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $certSubject `
        -CertStoreLocation "Cert:\LocalMachine\My" -KeyExportPolicy NonExportable `
        -NotAfter (Get-Date).AddYears(10)
}
if (-not (Test-Path "Cert:\LocalMachine\Root\$($cert.Thumbprint)")) {
    $cerPath = Join-Path $env:TEMP "PrivacyHelper_Local.cer"
    Export-Certificate -Cert $cert -FilePath $cerPath | Out-Null
    Import-Certificate -FilePath $cerPath -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
    Remove-Item $cerPath -Force -ErrorAction SilentlyContinue
}

# 3. Copy files (an existing installed cfg is kept)
$installDir = Join-Path $env:ProgramFiles "PrivacyHelper"
New-Item -ItemType Directory -Force -Path $installDir | Out-Null
$dstExe = Join-Path $installDir "PrivacyHelper.exe"
$dstCfg = Join-Path $installDir "PrivacyHelper.cfg"
Copy-Item $srcExe $dstExe -Force
if ((Test-Path $srcCfg) -and -not (Test-Path $dstCfg)) { Copy-Item $srcCfg $dstCfg }

# 4. Sign
$sig = Set-AuthenticodeSignature -FilePath $dstExe -Certificate $cert
if ($sig.Status -ne "Valid") { throw "Signature status: $($sig.Status) - $($sig.StatusMessage)" }

# 5. Desktop shortcut
$lnkPath = Join-Path ([Environment]::GetFolderPath("Desktop")) "PrivacyHelper.lnk"
$shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut($lnkPath)
$shortcut.TargetPath = $dstExe
$shortcut.WorkingDirectory = $installDir
$shortcut.Description = "Remote Desktop Privacy Screen"
$shortcut.Save()

Write-Host "Installation complete: $dstExe" -ForegroundColor Green
Write-Host "Config file: $dstCfg"
Read-Host "Press Enter to exit"
