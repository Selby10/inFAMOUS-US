# whompay/inFAMOUSreborn (latest) + the enhancements from Selby10/inFAMOUS-US, built with your own disc files. Run it again to update.
# Reads the disc files, FSR/DLSS files, saves and settings of the install given with -Install. Does not change it.
param(
  [string]$Next    = "F:\SteamLibrary\steamapps\common\inFamous PC Next",
  [string]$Install = "F:\SteamLibrary\steamapps\common\inFamous (US) PC",
  [string]$Python  = "",
  [string]$Bundle  = "https://github.com/Selby10/inFAMOUS-US.git"   # your GitHub; a .bundle file works too
)
$ErrorActionPreference = "Stop"
$env:CFLAGS = "/w"; $env:CXXFLAGS = "/w"
$branch = "enhanced-next"
$disc = "$Install\Infamous (US)"

function Invoke-Git { & git @args; if ($LASTEXITCODE) { throw "git $($args -join ' ') failed" } }
function Copy-Tree($From, $To) {
  robocopy $From $To /E /NFL /NDL /NJH /NJS | Out-Null
  if ($LASTEXITCODE -ge 8) { throw "Copy of $From failed" }
}

if (!(Get-Command git -ErrorAction SilentlyContinue)) { throw "git was not found on PATH" }
if ($Bundle -notlike "https://*" -and !(Test-Path -LiteralPath $Bundle)) { throw "Missing $Bundle" }
if (!(Test-Path -LiteralPath "$disc\PS3_GAME\USRDIR\EBOOT.elf")) { throw "No EBOOT.elf in $disc" }
if (!$Python) {
  foreach ($p in "$env:LOCALAPPDATA\Python\pythoncore-3.14-64\python.exe","C:\Program Files\Python315\python.exe") {
    if (Test-Path -LiteralPath $p) { $Python = $p; break }
  }
}
if (!$Python -or !(Test-Path -LiteralPath $Python)) { throw "Python not found - pass -Python <full path to python.exe>" }

# 1. Source: whompay's repository, then your enhancements from your GitHub
if (!(Test-Path -LiteralPath "$Next\.git")) {
  if (Test-Path -LiteralPath $Next) { throw "$Next exists but is not a git checkout" }
  Invoke-Git clone --quiet --config core.autocrlf=false https://github.com/whompay/inFAMOUSreborn.git $Next
}
if (& git -C $Next status --porcelain --untracked-files=no) { throw "$Next has local changes - commit them first" }
Invoke-Git -C $Next fetch --quiet origin
$remote = $branch   # online it is called enhanced once the old branches are gone
if ($Bundle -like "https://*") { & git ls-remote --exit-code --heads $Bundle "refs/heads/$branch" | Out-Null; if ($LASTEXITCODE -eq 2) { $remote = "enhanced" } }
Invoke-Git -C $Next fetch --quiet $Bundle "+refs/heads/${remote}:refs/remotes/bundle/$branch"
& git -C $Next show-ref --verify --quiet "refs/heads/$branch"
if ($LASTEXITCODE) { Invoke-Git -C $Next checkout --quiet --no-track -b $branch "bundle/$branch" }
else { Invoke-Git -C $Next checkout --quiet $branch; Invoke-Git -C $Next merge --quiet --ff-only "bundle/$branch" }
Write-Host "Source: $branch in $Next"

# 2. FSR (with frame generation) and DLSS files you already downloaded
foreach ($kit in "fsr","dlss") {
  $from = Get-ChildItem -Path "$Install\.installer\upscalers" -Directory -Filter "$kit-sdk-*" -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($from) { Copy-Tree $from.FullName "$Next\$kit-sdk"; Write-Host "$kit files copied" }
  else { Write-Warning "No $kit files in $Install\.installer\upscalers - those options will be missing" }
}

# 3. Generate the game code from your disc files and build, with whompay's own installer
& "$Next\installer\bin\infamous-installer.exe" install --root $Next --game $disc --python $Python --yes
if ($LASTEXITCODE) { throw "The installer stopped (code $LASTEXITCODE). Send me the text above and $Next\infamous-recomp\build-install.log" }
$exe = "$Next\infamous-recomp\build-install\inFamousRecomp.exe"
if (!(Test-Path -LiteralPath $exe)) { throw "No game exe at $exe" }

# 4. Copies of your saves and settings, the first time only
$from = "$Install\infamous-recomp"; $to = "$Next\infamous-recomp"
if ((Test-Path -LiteralPath "$from\gamedata\dev_hdd0\home") -and !(Test-Path -LiteralPath "$to\gamedata\dev_hdd0\home")) {
  Copy-Tree "$from\gamedata" "$to\gamedata"; Write-Host "Saves copied"
}
if ((Test-Path -LiteralPath "$from\settings.ini") -and !(Test-Path -LiteralPath "$to\settings.ini")) {
  Copy-Item -LiteralPath "$from\settings.ini" -Destination "$to\settings.ini"; Write-Host "Settings copied"
}
Write-Host "`nDone. Launch: $Next\Play inFamous.cmd"
