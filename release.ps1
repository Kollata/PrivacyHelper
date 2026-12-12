# release.ps1 - build, package, commit, tag and push a PrivacyHelper release.
# Run from the repository root in "Developer PowerShell" (x64):
#   powershell -ExecutionPolicy Bypass -File .\release.ps1 -Version v0.3.0
param([Parameter(Mandatory = $true)][ValidatePattern('^v\d+\.\d+\.\d+$')][string]$Version)

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

function Run([string]$exe, [string[]]$arguments) {
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$exe $($arguments -join ' ') failed (exit code $LASTEXITCODE)" }
}

# 1. Pre-flight checks
$files = @(
    "PrivacyHelper_en.cpp", "PrivacyHelper.cfg", "install_privacyhelper.ps1",
    "README.md", "README-ZH.md", "LICENSE", "release.ps1",
    "docs/release-notes/$Version-en.md", "docs/release-notes/$Version-zh.md"
)
foreach ($f in $files) { if (-not (Test-Path $f)) { throw "Missing file: $f" } }
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw "cl.exe not found. Use Developer PowerShell." }
if ($env:VSCMD_ARG_TGT_ARCH -and $env:VSCMD_ARG_TGT_ARCH -ne "x64") { throw "This is not an x64 build environment." }
if ((git branch --show-current) -ne "main") { throw "Not on branch main." }
if (git tag -l $Version) { throw "Tag $Version already exists." }
if (Select-String -Path "PrivacyHelper.cfg" -Pattern 'C:\\Users\\(?!YourName)' -Quiet) {
    throw "PrivacyHelper.cfg contains a personal user path. Replace it before publishing."
}

# 2. Build from the current source and package
$dist = Join-Path $PSScriptRoot "dist"
$pkg = Join-Path $dist "package"
if (Test-Path $dist) { Remove-Item $dist -Recurse -Force }
New-Item -ItemType Directory -Force -Path $pkg | Out-Null

Run "cl.exe" @(
    "/utf-8", "/EHsc", "/O2", "/std:c++17", "/DUNICODE", "/D_UNICODE", "PrivacyHelper_en.cpp",
    "/Fo$dist\", "/Fe$pkg\PrivacyHelper.exe",
    "/link", "/SUBSYSTEM:WINDOWS", "/MANIFEST:EMBED", "/MANIFESTUAC:level='asInvoker' uiAccess='true'"
)
Copy-Item "PrivacyHelper.cfg", "install_privacyhelper.ps1", "LICENSE" $pkg
$zip = Join-Path $dist "PrivacyHelper-$Version-Windows-x64.zip"
Compress-Archive -Path "$pkg\*" -DestinationPath $zip

# 3. Stop tracking the binary and ignore build output
$ignore = if (Test-Path ".gitignore") { @(Get-Content ".gitignore") } else { @() }
$add = @("dist/", "*.exe", "*.obj") | Where-Object { $ignore -notcontains $_ }
if ($add) { Set-Content ".gitignore" -Value ($ignore + $add) -Encoding ASCII }
Run "git" @("rm", "--cached", "--ignore-unmatch", "-q", "PrivacyHelper.exe")
Run "git" (@("add", "--", ".gitignore") + $files)

# 4. Review, then commit, tag and push
git status --short
if ((Read-Host "Commit, tag $Version and push? (y/N)") -ne "y") {
    git reset -q
    Write-Host "Cancelled. Nothing was committed."
    exit 0
}
git diff --cached --quiet
if ($LASTEXITCODE -ne 0) { Run "git" @("commit", "-m", "Release $Version") }
Run "git" @("tag", "-a", $Version, "-m", "PrivacyHelper $Version")
Run "git" @("push", "origin", "main")
Run "git" @("push", "origin", $Version)

Write-Host ""
Write-Host "Pushed $Version. Now create the GitHub Release and upload:" -ForegroundColor Green
Write-Host $zip
