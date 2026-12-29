$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
Set-Location $repoRoot

$cmake = @(
    "C:\Program Files\CMake\bin\cmake.exe",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe",
    "C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
) | Where-Object { Test-Path $_ } | Select-Object -First 1

if (-not $cmake) { throw "CMake nao encontrado." }

$ps2RuntimeCpp = Join-Path $repoRoot "tools\PS2Recomp\ps2xRuntime\src\lib\ps2_runtime.cpp"
$mainCpp       = Join-Path $repoRoot "src\main.cpp"
$releaseExe    = Join-Path $repoRoot "build\Release\AlteredBeastPC.exe"
$runtimeDir    = Join-Path $repoRoot "launcher\tools\runtime"
$launcherExe   = Join-Path $runtimeDir "AlteredBeastPC.exe"
$recompRelDir  = Join-Path $repoRoot "release_recomplauncher"
$recompJson    = Join-Path $repoRoot "recomplauncher.json"

Write-Host "[1/5] Compilando build LIMPA (sem Console F2) para o Launcher e RecompLauncher..."
$env:CL = "/DAB_RELEASE_NO_DEV_CONSOLE"
try {
    (Get-Item $ps2RuntimeCpp).LastWriteTime = Get-Date
    (Get-Item $mainCpp).LastWriteTime = Get-Date

    & $cmake --build tools\PS2Recomp\build --config Release --target ps2_runtime
    if ($LASTEXITCODE -ne 0) { throw "Falha ao compilar ps2_runtime (sem F2)." }

    & $cmake --build build --config Release --target AlteredBeastPC
    if ($LASTEXITCODE -ne 0) { throw "Falha ao compilar AlteredBeastPC (sem F2)." }

    & $releaseExe --verify
    if ($LASTEXITCODE -ne 0) { throw "Falha no --verify da build do Launcher." }

    # Confirma em binario que o Console F2 foi removido completamente
    $hasDevStr = Select-String -Path $releaseExe -SimpleMatch "DEV CONSOLE (F2)" -Quiet
    if ($hasDevStr) { throw "ERRO: string 'DEV CONSOLE (F2)' ainda presente no binario do Launcher!" }

    Write-Host "[2/5] Copiando binario limpo e DLLs para launcher\tools\runtime\..."
    New-Item -ItemType Directory -Path $runtimeDir -Force | Out-Null
    Copy-Item $releaseExe $launcherExe -Force
    Get-ChildItem (Join-Path $repoRoot "build\Release\*.dll") -ErrorAction SilentlyContinue | ForEach-Object {
        Copy-Item $_.FullName (Join-Path $runtimeDir $_.Name) -Force
    }

    Write-Host "[3/5] Compilando AlteredBeastLauncher.exe..."
} finally {
    Remove-Item Env:\CL -ErrorAction SilentlyContinue
}

& $cmake --build build --config Release --target AlteredBeastLauncher
if ($LASTEXITCODE -ne 0) { throw "Falha ao compilar AlteredBeastLauncher." }

Write-Host "[4/5] Montando pasta portatil organizada em release_recomplauncher\ (bin/, assets/, Launcher + recomplauncher.json)..."
if (Test-Path $recompRelDir) {
    Remove-Item $recompRelDir -Recurse -Force
}
$recompBinDir    = Join-Path $recompRelDir "bin"
$recompAssetsDir = Join-Path $recompRelDir "assets"
New-Item -ItemType Directory -Path $recompBinDir -Force | Out-Null
New-Item -ItemType Directory -Path $recompAssetsDir -Force | Out-Null

# Raiz limpa: apenas AlteredBeastLauncher.exe + recomplauncher.json + pastas bin/ e assets/
Copy-Item (Join-Path $repoRoot "launcher\AlteredBeastLauncher.exe") (Join-Path $recompRelDir "AlteredBeastLauncher.exe") -Force
if (Test-Path $recompJson) {
    Copy-Item $recompJson (Join-Path $recompRelDir "recomplauncher.json") -Force
}
if (Test-Path (Join-Path $repoRoot "launcher\assets\Background.jpg")) {
    Copy-Item (Join-Path $repoRoot "launcher\assets\Background.jpg") (Join-Path $recompAssetsDir "Background.jpg") -Force
}

# Executável do jogo (sem F2) + todas as DLLs organizadas dentro de bin/
Copy-Item $launcherExe (Join-Path $recompBinDir "AlteredBeastPC.exe") -Force
Get-ChildItem (Join-Path $repoRoot "build\Release\*.dll") -ErrorAction SilentlyContinue | ForEach-Object {
    Copy-Item $_.FullName (Join-Path $recompBinDir $_.Name) -Force
}

Write-Host "[5/5] Restaurando build\Release\AlteredBeastPC.exe COM Console F2 ativo para testes..."
(Get-Item $ps2RuntimeCpp).LastWriteTime = Get-Date
(Get-Item $mainCpp).LastWriteTime = Get-Date

& $cmake --build tools\PS2Recomp\build --config Release --target ps2_runtime
if ($LASTEXITCODE -ne 0) { throw "Falha ao restaurar ps2_runtime (dev)." }

& $cmake --build build --config Release --target AlteredBeastPC
if ($LASTEXITCODE -ne 0) { throw "Falha ao restaurar AlteredBeastPC (dev)." }

& $releaseExe --verify
if ($LASTEXITCODE -ne 0) { throw "Falha no --verify da build de testes." }

$devHasF2 = Select-String -Path $releaseExe -SimpleMatch "DEV CONSOLE (F2)" -Quiet
$launcherHasF2 = Select-String -Path $launcherExe -SimpleMatch "DEV CONSOLE (F2)" -Quiet
$recompHasF2 = Select-String -Path (Join-Path $recompBinDir "AlteredBeastPC.exe") -SimpleMatch "DEV CONSOLE (F2)" -Quiet
Write-Host "RESULTADO: dev(F2=$devHasF2) | launcher(F2=$launcherHasF2) | release_recomplauncher/bin(F2=$recompHasF2)"
if (-not $devHasF2 -or $launcherHasF2 -or $recompHasF2) { throw "Validacao de estado do Console F2 falhou!" }

Write-Host "=== CONTEUDO DA RAIZ release_recomplauncher\ ==="
Get-ChildItem $recompRelDir | Select-Object Name, Mode, Length | Format-Table -AutoSize
Write-Host "=== CONTEUDO DE release_recomplauncher\bin\ ==="
Write-Host ("Total de arquivos em bin/: " + (Get-ChildItem $recompBinDir).Count)
