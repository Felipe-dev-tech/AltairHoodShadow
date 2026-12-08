# Altair Hood Shadow - remove o plugin. Guarda os logs em .\logs\<data>\ e apaga SOMENTE os arquivos deste plugin.
# Altair Hood Shadow - removes the plugin. Keeps its logs in .\logs\<date>\ and deletes ONLY this plugin's files.
# Uso / usage:  powershell -ExecutionPolicy Bypass -File Uninstall-HoodShadow.ps1 [-Game "<pasta do jogo / game folder>"]
param([string]$Game)

$ErrorActionPreference = 'Stop'
if (-not $Game) {
    foreach ($k in 'HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam') {
        $p = Get-ItemProperty $k -ErrorAction SilentlyContinue
        foreach ($s in @($p.SteamPath, $p.InstallPath) | Where-Object { $_ }) {
            $libs = @($s)
            $vdf = Join-Path $s 'steamapps\libraryfolders.vdf'
            if (Test-Path $vdf) { foreach ($m in [regex]::Matches((Get-Content $vdf -Raw), '"path"\s+"([^"]+)"')) { $libs += $m.Groups[1].Value.Replace('\\', '\') } }
            foreach ($l in $libs) {
                $g = Join-Path $l 'steamapps\common\Assassins Creed'
                if (-not $Game -and (Test-Path (Join-Path $g 'AssassinsCreed_Dx9.exe'))) { $Game = $g }
            }
        }
    }
}
if (-not $Game) { throw 'Pasta do jogo nao encontrada. Use -Game "<pasta>". / Game folder not found. Use -Game "<folder>".' }
$scripts = Join-Path $Game 'scripts'
if (Get-Process -Name 'AssassinsCreed_*' -ErrorAction SilentlyContinue) { throw 'Feche o jogo antes. / Close the game first.' }

$logs = @(Get-ChildItem -LiteralPath $scripts -File | Where-Object { $_.Name -like 'AltairHoodShadow_*.log' -and $_.Name -notlike 'AltairHoodShadow_Diag*' })
$dest = Join-Path $PSScriptRoot ("logs\{0:yyyyMMdd_HHmmss}" -f (Get-Date))
if ($logs.Count) { New-Item -ItemType Directory -Force $dest | Out-Null; foreach ($l in $logs) { Copy-Item -LiteralPath $l.FullName $dest } }
$ours = @('AltairHoodShadow.asi', 'AltairHoodShadow.ini') + ($logs | ForEach-Object Name)
foreach ($f in $ours) {
    $p = Join-Path $scripts $f
    if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Confirm:$false; Write-Host "removido / removed: $f" }
}
if ($logs.Count) { Write-Host "Logs: $((Resolve-Path $dest).Path)" }
