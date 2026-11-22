# Runs all Unity EditMode tests in batchmode; exits non-zero on any failure.
param([string]$Unity = $(if ($env:UNITY) { $env:UNITY } else { 'G:/unity/6000.3.28f1/Editor/Unity.exe' }))
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$root = (Resolve-Path "$here/../..").Path
cmake -S $root -B "$root/build"; if ($LASTEXITCODE) { exit $LASTEXITCODE }
cmake --build "$root/build" --config Release --target unity_package; if ($LASTEXITCODE) { exit $LASTEXITCODE }
New-Item -ItemType Directory -Force "$here/Logs" | Out-Null
$xml = "$here/Logs/editmode.xml"
Remove-Item $xml -ErrorAction SilentlyContinue
& $Unity -batchmode -nographics -projectPath $here -runTests -testPlatform EditMode -testResults $xml -logFile "$here/Logs/editor.log" | Out-Null
$code = $LASTEXITCODE
if (Test-Path $xml) {
  $r = ([xml](Get-Content $xml)).'test-run'
  Write-Host "total=$($r.total) passed=$($r.passed) failed=$($r.failed)"
} else { Write-Host "no results file; see Logs/editor.log"; if (-not $code) { $code = 1 } }
exit $code
