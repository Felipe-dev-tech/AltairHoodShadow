# Altair Hood Shadow - instala o plugin em <jogo>\scripts (so copia AltairHoodShadow.asi e AltairHoodShadow.ini).
# Altair Hood Shadow - installs the plugin into <game>\scripts (only copies AltairHoodShadow.asi and AltairHoodShadow.ini).
# Uso / usage:  powershell -ExecutionPolicy Bypass -File Install-HoodShadow.ps1 [-Game "<pasta do jogo / game folder>"]
# Registra hashes da pasta do jogo antes/depois em .\hashes (prova de que nada do jogo foi alterado).
param([string]$Game)

$ErrorActionPreference = 'Stop'

function Find-Game {
    $cands = @()
    foreach ($k in 'HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam') {
        $p = (Get-ItemProperty $k -ErrorAction SilentlyContinue)
        foreach ($v in 'SteamPath', 'InstallPath') { if ($p -and $p.$v) { $cands += $p.$v } }
    }
    $libs = @()
    foreach ($s in $cands | Select-Object -Unique) {
        $libs += $s
        $vdf = Join-Path $s 'steamapps\libraryfolders.vdf'
        if (Test-Path $vdf) {
            foreach ($m in [regex]::Matches((Get-Content $vdf -Raw), '"path"\s+"([^"]+)"')) { $libs += $m.Groups[1].Value.Replace('\\', '\') }
        }
    }
    foreach ($l in $libs | Select-Object -Unique) {
        $g = Join-Path $l 'steamapps\common\Assassins Creed'
        if (Test-Path (Join-Path $g 'AssassinsCreed_Dx9.exe')) { return $g }
    }
    return $null
}

if (-not $Game) { $Game = Find-Game }
if (-not $Game -or -not (Test-Path (Join-Path $Game 'AssassinsCreed_Dx9.exe'))) {
    throw 'Pasta do jogo nao encontrada. Use -Game "<pasta>". / Game folder not found. Use -Game "<folder>".'
}
$scripts = Join-Path $Game 'scripts'
$asi = @((Join-Path $PSScriptRoot 'AltairHoodShadow.asi'), (Join-Path $PSScriptRoot 'bin\AltairHoodShadow.asi')) | Where-Object { Test-Path $_ } | Select-Object -First 1
$ini = Join-Path $PSScriptRoot 'AltairHoodShadow.ini'
$hashDir = Join-Path $PSScriptRoot 'hashes'

function Get-SharedHash([string]$File) {
    $fs = [IO.File]::Open($File, 'Open', 'Read', 'ReadWrite, Delete')
    try { $sha = [Security.Cryptography.SHA256]::Create(); ([BitConverter]::ToString($sha.ComputeHash($fs))).Replace('-', '') }
    finally { $fs.Dispose() }
}
function Write-HashManifest([string]$Path) {
    Get-ChildItem $Game -Recurse -File | ForEach-Object {
        [pscustomobject]@{ File = $_.FullName.Substring($Game.Length + 1); Length = $_.Length; SHA256 = Get-SharedHash $_.FullName }
    } | Export-Csv $Path -NoTypeInformation -Encoding UTF8
}

if (Get-Process -Name 'AssassinsCreed_*' -ErrorAction SilentlyContinue) { throw 'Feche o jogo antes de instalar. / Close the game first.' }
if (-not $asi) { throw 'AltairHoodShadow.asi nao encontrado ao lado do script. / AltairHoodShadow.asi not found next to the script.' }
if (-not (Test-Path $ini)) { throw "AltairHoodShadow.ini nao encontrado / not found: $ini" }
if (-not (Test-Path $scripts)) { throw "Pasta scripts nao encontrada (instale um carregador de .asi) / scripts folder not found (install an ASI loader): $scripts" }

Write-Host "Jogo / game: $Game"
$stamp = '{0:yyyyMMdd_HHmmss}' -f (Get-Date)
New-Item -ItemType Directory -Force $hashDir | Out-Null
$before = Join-Path $hashDir "install_before_$stamp.csv"
$after  = Join-Path $hashDir "install_after_$stamp.csv"
Write-Host 'Calculando hashes (antes) / hashing (before)...'
Write-HashManifest $before

# um ini ja existente e preservado (configuracoes do usuario) / an existing ini is kept (user settings)
Copy-Item $asi (Join-Path $scripts 'AltairHoodShadow.asi') -Force
if (-not (Test-Path (Join-Path $scripts 'AltairHoodShadow.ini'))) { Copy-Item $ini (Join-Path $scripts 'AltairHoodShadow.ini') }

Write-Host 'Calculando hashes (depois) / hashing (after)...'
Write-HashManifest $after
$b = @{}; Import-Csv $before | ForEach-Object { $b[$_.File] = $_.SHA256 }
$a = @{}; Import-Csv $after  | ForEach-Object { $a[$_.File] = $_.SHA256 }
$diff = @()
foreach ($k in $b.Keys) { if (-not $a.ContainsKey($k)) { $diff += "REMOVIDO   $k" } elseif ($a[$k] -ne $b[$k]) { $diff += "ALTERADO   $k" } }
foreach ($k in $a.Keys) { if (-not $b.ContainsKey($k)) { $diff += "NOVO       $k" } }
$diff | Sort-Object | Set-Content (Join-Path $hashDir "install_diff_$stamp.txt") -Encoding UTF8
Write-Host 'Diferencas na pasta do jogo / changes in the game folder:'; $diff | Sort-Object
Write-Host 'Instalado. F9 liga/desliga o efeito. / Installed. F9 toggles the effect.'
