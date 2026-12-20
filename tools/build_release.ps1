<#
  ARSH SSD RECOVERY PRO - full release build (Windows 11 x64).

  Requirements: Visual Studio 2022 17.12+ (Desktop C++ + .NET desktop workloads),
  .NET 10 SDK, CMake 3.20+, and WiX v5 (restored automatically via NuGet).

  Steps:
    1. Build the native engine DLL (MSBuild, Release x64).
    2. Build and run the native GoogleTest suite (CMake).
    3. Run the managed xUnit tests against the native engine.
    4. Publish the WPF app self-contained for win-x64.
    5. Build the MSI with WiX.
  The script stops at the first failure: a release is only produced when all tests pass.
#>
[CmdletBinding()]
param(
    [switch]$SkipNativeTests,
    [string]$Configuration = "Release"
)
$ErrorActionPreference = "Stop"
$root = Resolve-Path (Join-Path $PSScriptRoot "..")
$artifacts = Join-Path $root "artifacts"
New-Item -ItemType Directory -Force -Path $artifacts | Out-Null

function Invoke-Step([string]$name, [scriptblock]$body) {
    Write-Host "==> $name" -ForegroundColor Cyan
    & $body
    if ($LASTEXITCODE -ne 0) { throw "$name failed (exit code $LASTEXITCODE)" }
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
$msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
if (-not $msbuild) { throw "MSBuild not found. Install Visual Studio 2022 with the C++ desktop workload." }

Invoke-Step "Native engine (MSBuild)" {
    & $msbuild (Join-Path $root "engine\msvc\ArshEngine.vcxproj") /p:Configuration=$Configuration /p:Platform=x64 /m /nologo /v:minimal
}

if (-not $SkipNativeTests) {
    Invoke-Step "Native tests: configure" { cmake --preset windows-x64 -S (Join-Path $root "engine") }
    Invoke-Step "Native tests: build" { cmake --build (Join-Path $root "engine\build") --config $Configuration --target arsh_tests }
    Invoke-Step "Native tests: run" {
        & (Join-Path $root "engine\build\$Configuration\arsh_tests.exe") --gtest_output="xml:$artifacts\native-test-results.xml"
    }
}

Invoke-Step "Managed tests (xUnit)" {
    dotnet test (Join-Path $root "app\tests\ArshRecovery.Tests\ArshRecovery.Tests.csproj") -c $Configuration `
        --logger "trx;LogFileName=$artifacts\managed-test-results.trx"
}

$publish = Join-Path $artifacts "publish"
if (Test-Path $publish) { Remove-Item -Recurse -Force $publish }
Invoke-Step "Publish WPF app (self-contained win-x64)" {
    dotnet publish (Join-Path $root "app\src\ArshRecovery.App\ArshRecovery.App.csproj") -c $Configuration -r win-x64 `
        --self-contained true -p:PublishReadyToRun=true -o $publish
}
if (-not (Test-Path (Join-Path $publish "ArshEngine.dll"))) { throw "ArshEngine.dll missing from publish output" }

Invoke-Step "Installer (WiX)" {
    dotnet build (Join-Path $root "installer\ArshSSDRecoveryPro.Installer.wixproj") -c $Configuration -p:PublishDir=$publish
}

Write-Host ""
Write-Host "Release artifacts:" -ForegroundColor Green
Get-ChildItem (Join-Path $artifacts "installer") -Filter *.msi | ForEach-Object { Write-Host "  $($_.FullName)" }
