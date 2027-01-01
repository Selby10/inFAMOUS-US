# Opens a page in the browser: the game's pictures next to the HD ones, to mark what needs more work. It can be used while
# make-hd-textures.ps1 is still running. The marks are used the next time that script writes the packs.
param(
  [string]$Next = $PSScriptRoot,
  [string]$Work = "F:\SteamLibrary\steamapps\common\inFamous HD Work"
)
$ErrorActionPreference = "Stop"
$py = "$Work\env\Scripts\python.exe"
if (!(Test-Path -LiteralPath $py)) { throw "Run make-hd-textures.ps1 first: $py is not there" }
& $py -W ignore "$Next\infamous-recomp\tools\texture_review.py" $Work $Next
