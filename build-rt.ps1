# Builds this worktree (infamous-recomp + ps3recomp) into infamous-recomp\build-rt, using the generated game code
# from an existing install. It does not touch build-install or the install's own launcher.
param(
  [string]$Install = "F:\SteamLibrary\steamapps\common\inFamous (US) PC",
  [string]$Python  = "C:\Program Files\Python315\python.exe"
)
$ErrorActionPreference = "Stop"
# Hide compiler warnings (errors still show). Takes effect on a fresh build folder.
$env:CFLAGS = "/w"; $env:CXXFLAGS = "/w"
$src  = Join-Path $PSScriptRoot "infamous-recomp"
$old  = Join-Path $Install "infamous-recomp"
$out  = Join-Path $src "build-rt"
if (!(Test-Path "$old\recompiled\ppu_recomp.h")) { throw "No generated code in $old\recompiled" }

# Bring in generated code; files already in the test tree are never overwritten.
foreach ($d in "recompiled","spu","assets") {
  if (!(Test-Path "$old\$d")) { continue }
  robocopy "$old\$d" "$src\$d" /E /XC /XN /XO /NFL /NDL /NJH /NJS | Out-Null
  if ($LASTEXITCODE -ge 8) { throw "Copy of $d failed" }
}

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -property installationPath
$dev = "$vs\Common7\Tools\VsDevCmd.bat"
cmd /c "`"$dev`" -arch=x64 -host_arch=x64 >nul && set" | ForEach-Object {
  if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($matches[1])" $matches[2] }
}

$opts = @("-S",$src,"-B",$out,"-G","Ninja","-DCMAKE_C_COMPILER=clang-cl","-DCMAKE_CXX_COMPILER=clang-cl",
  "-DCMAKE_BUILD_TYPE=Release","-DCMAKE_C_FLAGS=/DWIN32 /D_WINDOWS /w","-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /w","-DPORT_PPU_REGCACHE=ON","-DPORT_PPU_MEMLEAN=ALL","-DPORT_PGO=USE",
  "-DPORT_PGO_PROFILE=$PSScriptRoot\installer\pgo\infamous.profdata",
  "-DPS3RECOMP_DIR=$PSScriptRoot\ps3recomp","-DPython3_EXECUTABLE=$Python")
$cache = "$old\build-install\CMakeCache.txt"
if (Test-Path $cache) {
  $sfo = Select-String -Path $cache -Pattern '^INFAMOUS_GAME_SFO:[^=]*=(.+)$' | Select-Object -First 1
  if ($sfo) { $opts += "-DINFAMOUS_GAME_SFO=$($sfo.Matches[0].Groups[1].Value)" }
}
# FSR / DLSS SDKs are not in the GitHub repo: use the ones the normal install was built with.
foreach ($n in "FSR","DLSS") {
  $dir = "$Install\$($n.ToLower())-sdk"
  if (Test-Path $cache) {
    $m = Select-String -Path $cache -Pattern "^PS3RECOMP_${n}_SDK:[^=]*=(.+)$" | Select-Object -First 1
    if ($m -and (Test-Path $m.Matches[0].Groups[1].Value)) { $dir = $m.Matches[0].Groups[1].Value }
  }
  if (Test-Path $dir) { $opts += "-DPS3RECOMP_${n}_SDK=$dir"; Write-Host "$n SDK: $dir" }
  else { Write-Warning "$n SDK not found at $dir - its menu options will be missing" }
  Set-Variable "sdk$n" $dir
}
& cmake @opts
if ($LASTEXITCODE) { throw "Configure failed" }
& cmake --build $out --parallel 4 -- -k 0 2>&1 | Tee-Object "$PSScriptRoot\build-rt.log"
if ($LASTEXITCODE) { throw "Build failed - send build-rt.log" }

# Runtime DLLs that the normal build has and this one lacks.
Get-ChildItem "$old\build-install\*.dll" -ErrorAction SilentlyContinue | ForEach-Object {
  if (!(Test-Path "$out\$($_.Name)")) { Copy-Item $_.FullName $out }
}
# Launcher: runs from the install folder (game data, settings) but starts the exe built here.
$play = "$Install\Play inFamous.cmd"
$exe  = "$out\inFamousRecomp.exe"
$launch = "$Install\Play rt.cmd"
$done = $false
if (Test-Path $play) {
  $lines = Get-Content $play | ForEach-Object {
    if ($_ -match '^"[^"]*inFamousRecomp[^"]*\.exe"\s+("[^"]+")') {
      "`"$exe`" $($matches[1]) > `"$out\play.out.log`" 2> `"$out\play.err.log`""
    } else { $_ }
  }
  $done = [bool]($lines -match [regex]::Escape($exe))
  if ($done) { $lines | Set-Content $launch -Encoding Default }
}
if ($done) { Write-Host "Done. Launch with: $launch   (logs: $out\play.err.log)" }
else { Write-Host "Done. Exe: $exe (could not create a launcher from $play)" }
