# HD texture packs (4K and 1080p) from your own disc files, made on your own AMD Radeon RX 9000 card.
# -Trial: what the whole city shares (walls, wood, paving, Cole) and one block, to look at first. Without it: everything; what the trial
# enlarged is kept and used. It can be stopped and started again.
param(
  [switch]$Trial,
  [string]$Next   = $PSScriptRoot,
  [string]$Usrdir = "F:\SteamLibrary\steamapps\common\inFamous (US) PC\Infamous (US)\PS3_GAME\USRDIR",
  [string]$Work   = "F:\SteamLibrary\steamapps\common\inFamous HD Work",
  [string]$Python = "$env:LOCALAPPDATA\Python\pythoncore-3.14-64\python.exe",
  [string]$Gpu    = "gfx1201"      # RX 9070 / 9070 XT; gfx1200 = RX 9060 XT
)
$ErrorActionPreference = "Stop"
if (!(Test-Path -LiteralPath $Usrdir)) { throw "No game files at $Usrdir" }
if (!(Test-Path -LiteralPath $Python)) { throw "Python 3.14 not found at $Python - AMD's tools need 3.11 to 3.14. Pass -Python <full path>" }
New-Item -ItemType Directory -Force -Path $Work | Out-Null
# Downloads and the compiled programs for the graphics card stay in the work folder, not on drive C
$env:PIP_CACHE_DIR = "$Work\cache\pip"; $env:AMD_COMGR_CACHE_DIR = "$Work\cache\comgr"; $env:MIOPEN_USER_DB_PATH = "$Work\cache\miopen"; $env:MIOPEN_CUSTOM_CACHE_DIR = "$Work\cache\miopen"
$py = "$Work\env\Scripts\python.exe"
$check = "import torch, spandrel, sys; sys.exit(0 if torch.cuda.is_available() else 1)"
$ready = $false
if (Test-Path -LiteralPath $py) { & $py -W ignore -c $check; $ready = $LASTEXITCODE -eq 0 }
if (!$ready) {
  Write-Host "Setting up the AI tools in $Work\env (several GB, the first time only)"
  if (!(Test-Path -LiteralPath $py)) { & $Python -m venv "$Work\env"; if ($LASTEXITCODE) { throw "Could not make $Work\env" } }
  & $py -m pip install --quiet --disable-pip-version-check --index-url https://stable.repo.amd.com/rocm/whl-next/ "torch[device-$Gpu]==2.15.0+rocm10.2.0" "torchvision[device-$Gpu]==0.29.2+rocm10.2.0"
  if ($LASTEXITCODE) { throw "AMD's PyTorch could not be installed. Send me the text above" }
  & $py -m pip install --quiet --disable-pip-version-check spandrel numpy "pillow>=11.2"
  if ($LASTEXITCODE) { throw "The other tools could not be installed. Send me the text above" }
  & $py -W ignore -c $check
  if ($LASTEXITCODE) { throw "PyTorch does not see the graphics card. Update AMD Adrenalin (26.11.2 or newer), restart the PC and run this again" }
}
$more = @(); if ($Trial) { $more = "--only", "/core.xpp,/B116.xpp", "--name", "PBRify Trial" }
& $py -W ignore "$Next\infamous-recomp\tools\hd_textures.py" $Usrdir $Work "$Next\mods" @more
if ($LASTEXITCODE) { throw "Stopped (code $LASTEXITCODE). Run the same command again to go on" }
