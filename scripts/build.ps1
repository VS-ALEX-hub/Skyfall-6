param(
  [ValidateSet('release', 'debug', 'm35-vs')] [string] $Preset = 'm35-vs',
  [string] $SdkBin,
  [string] $AgilityDir,
  [string] $WarpDll,
  [int] $Parallel = 2
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'No Visual Studio / Build Tools installation with the x64 C++ toolset was found.' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'

# vcvars64.bat shells out to vswhere itself and writes noise to stderr when it is not on PATH.
$env:PATH = "$(Split-Path -Parent $vswhere);$env:PATH"

Push-Location $root
try {
  $configureArgs = @('--preset', $Preset)
  if ($SdkBin) { $configureArgs += "-DGDK_SDK_BIN=$SdkBin" }
  if ($AgilityDir) { $configureArgs += "-DGDK_AGILITY_DIR=$AgilityDir" }
  if ($WarpDll) { $configureArgs += "-DGDK_WARP_DLL=$WarpDll" }
  if ($Preset -eq 'm35-vs') {
    # The Visual Studio generator discovers its own x64 compiler and avoids requiring
    # Ninja to be on PATH. Array invocation preserves cache paths containing spaces.
    & cmake @configureArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }
    & cmake --build --preset $Preset --parallel $Parallel
    if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
  } else {
    $ErrorActionPreference = 'Continue'
    $cfg = ($configureArgs | ForEach-Object { '"' + $_.Replace('"', '\"') + '"' }) -join ' '
    cmd /c "`"$vcvars`" >nul 2>&1 && cmake $cfg && cmake --build --preset $Preset --parallel $Parallel" 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
  }
} finally {
  Pop-Location
}
