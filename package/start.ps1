# SKYFALL start script (Windows PowerShell 5.1 or newer).
#   start.ps1                  checks everything, asks once for the folder of your own game copy, starts
#   start.ps1 -ChooseGame      asks for the folder again
#   start.ps1 -DryRun [-Game <folder>]   checks only, says in the console what it finds, starts nothing and keeps nothing
param([switch] $ChooseGame, [switch] $DryRun, [string] $Game, [double] $TestFreeGB = -1, [switch] $TestNoVulkan)
$ErrorActionPreference = 'Stop'
$app = $PSScriptRoot
$home_ = Split-Path $app
$data = Join-Path $home_ 'data'
$settingsFile = Join-Path $data 'settings.json'
$needFreeGB = 12
$script:problems = 0
Add-Type -AssemblyName System.Windows.Forms, System.Drawing

function Tell([string] $text) {
  if ($DryRun) { [Console]::WriteLine("PROBLEM: $($text -replace '\s*\n\s*', ' ')"); $script:problems++; return }
  [void][Windows.Forms.MessageBox]::Show($text, 'SKYFALL', 'OK', 'Information')
}
function Stop-Here([string] $text) { Tell $text; if (-not $DryRun) { exit 1 } }
function Ask([string] $text) {
  if ($DryRun) { Tell $text; return $true }
  [Windows.Forms.MessageBox]::Show($text, 'SKYFALL', 'YesNo', 'Question') -eq 'Yes'
}

# ---- the files of this download ----
$needed = @('gdkcompat.exe', 'gdkhost.exe', 'gdkrun.dll', 'GdkJob.cs', 'build.json', 'skyfall-start.png', 'tools\Bin\dxcompiler.dll', 'ffmpeg\avcodec-62.dll', 'ffmpeg\avutil-60.dll', 'ffmpeg\swresample-6.dll') + (0..7 | ForEach-Object { "gdktls_$_.dll" })
$missing = @($needed | Where-Object { -not (Test-Path -LiteralPath (Join-Path $app $_) -PathType Leaf) })
if ($missing) { Stop-Here "Files of SKYFALL are missing:`n$($missing -join ', ')`n`nUnpack the whole zip again. A virus scanner may also have taken them away." }
elseif ($DryRun) { Write-Output "ok: all $($needed.Count) program files are there" }
if ($home_ -match '[^\x20-\x7E]' -or $home_.Length -gt 120) { Stop-Here "Please move the SKYFALL folder to a short path with plain letters only, such as D:\SKYFALL.`nIt is now in: $home_" }
if (-not [Environment]::Is64BitOperatingSystem -or [Environment]::OSVersion.Version.Build -lt 19041) { Stop-Here 'SKYFALL needs 64-bit Windows 10 (version 2004) or newer.' }

# ---- one at a time ----
$once = New-Object Threading.Mutex($false, 'Local\SkyfallStart')
if (-not $DryRun) {
  if (-not $once.WaitOne(0)) { exit }
  if (Get-Process gdkhost -ErrorAction SilentlyContinue) { Stop-Here 'The game is already running.' }
}

# ---- your game copy ----
function Find-GameExe([string] $folder) {
  # the program the package itself names, else the only large 64-bit program in the folder
  if (-not $folder -or -not (Test-Path -LiteralPath $folder -PathType Container)) { return $null }
  $names = @()
  $config = Join-Path $folder 'MicrosoftGame.config'
  if (Test-Path -LiteralPath $config) { try { $names = @(([xml](Get-Content -LiteralPath $config -Raw)).SelectNodes('//*[local-name()="Executable"]') | ForEach-Object { $_.GetAttribute('Name') } | Where-Object { $_ }) } catch { } }
  foreach ($n in $names) { $p = Join-Path $folder $n; if ((Test-Path -LiteralPath $p -PathType Leaf) -and (Test-X64 $p)) { return $p } }
  $large = @(Get-ChildItem -LiteralPath $folder -Filter *.exe -File | Where-Object { $_.Length -gt 50MB -and (Test-X64 $_.FullName) })
  if ($large.Count -eq 1) { return $large[0].FullName }
  return $null
}
function Test-X64([string] $file) {
  $s = [IO.File]::OpenRead($file)
  try {
    $b = New-Object byte[] 4096; $n = $s.Read($b, 0, 4096)
    if ($n -lt 256 -or $b[0] -ne 0x4D -or $b[1] -ne 0x5A) { return $false }
    $pe = [BitConverter]::ToInt32($b, 0x3C)
    return $pe -gt 0 -and $pe + 6 -lt $n -and $b[$pe] -eq 0x50 -and $b[$pe + 1] -eq 0x45 -and [BitConverter]::ToUInt16($b, $pe + 4) -eq 0x8664
  } finally { $s.Dispose() }
}
$settings = [pscustomobject]@{ game = ''; memoryGB = 10 }
if (Test-Path -LiteralPath $settingsFile) {
  try { $kept = Get-Content -LiteralPath $settingsFile -Raw | ConvertFrom-Json; foreach ($k in 'game', 'memoryGB') { if ($kept.$k) { $settings.$k = $kept.$k } } } catch { Tell "The settings file could not be read and is made anew:`n$settingsFile" }
}
if ($Game) { $settings.game = $Game }
if ($ChooseGame) { $settings.game = '' }
$exe = Find-GameExe $settings.game
if ($DryRun) {
  if ($exe) { Write-Output "ok: game program found: $exe" }
  elseif ($settings.game) { Tell "The game was not found in: $($settings.game). Choose the folder of your own copy, the one that holds the game's program." }
  else { Tell 'No game folder has been chosen yet. SKYFALL contains no game; you need your own copy.' }
}
else {
  while (-not $exe) {
    $d = New-Object Windows.Forms.FolderBrowserDialog -Property @{ Description = "Choose the folder of your own copy of the game (the one that holds its program). SKYFALL contains no game. It asks only once."; ShowNewFolderButton = $false }
    if ($d.ShowDialog() -ne 'OK') { exit }
    $settings.game = $d.SelectedPath; $exe = Find-GameExe $settings.game
    if (-not $exe -and -not (Ask "The game was not found in:`n$($settings.game)`n`nIt has to be the folder that holds the game's program, unpacked and readable.`n`nChoose another folder?")) { exit }
  }
  [void][IO.Directory]::CreateDirectory($data)
  $settings | ConvertTo-Json | Set-Content -LiteralPath $settingsFile -Encoding UTF8
}

# ---- Vulkan ----
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class SkyfallVulkan {
  [StructLayout(LayoutKind.Sequential)] struct App { public int s; public IntPtr n; public IntPtr a; public uint av; public IntPtr e; public uint ev; public uint api; }
  [StructLayout(LayoutKind.Sequential)] struct Info { public int s; public IntPtr n; public uint f; public IntPtr app; public uint lc; public IntPtr l; public uint ec; public IntPtr e; }
  [DllImport("vulkan-1.dll")] static extern int vkCreateInstance(ref Info i, IntPtr a, out IntPtr o);
  [DllImport("vulkan-1.dll")] static extern void vkDestroyInstance(IntPtr i, IntPtr a);
  [DllImport("vulkan-1.dll")] static extern int vkEnumeratePhysicalDevices(IntPtr i, ref uint n, [In, Out] IntPtr[] d);
  [DllImport("vulkan-1.dll")] static extern void vkGetPhysicalDeviceProperties(IntPtr d, IntPtr p);
  // the name of the first graphics chip with Vulkan 1.3; empty: none
  public static string Find() {
    App a = new App(); a.api = (1u << 22) | (3u << 12);
    IntPtr pa = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(App))); Marshal.StructureToPtr(a, pa, false);
    Info i = new Info(); i.s = 1; i.app = pa; IntPtr inst;
    if (vkCreateInstance(ref i, IntPtr.Zero, out inst) != 0) return "";
    uint n = 0; vkEnumeratePhysicalDevices(inst, ref n, null); IntPtr[] d = new IntPtr[n]; if (n > 0) vkEnumeratePhysicalDevices(inst, ref n, d);
    string found = ""; IntPtr p = Marshal.AllocHGlobal(4096);
    for (uint k = 0; k < n && found == ""; ++k) {
      vkGetPhysicalDeviceProperties(d[k], p); uint v = (uint)Marshal.ReadInt32(p); int type = Marshal.ReadInt32(p, 16);
      if (type != 4 && ((v >> 22) & 0x7F) * 1000 + ((v >> 12) & 0x3FF) >= 1003) found = Marshal.PtrToStringAnsi(new IntPtr(p.ToInt64() + 20));
    }
    vkDestroyInstance(inst, IntPtr.Zero); return found;
  }
}
'@
$chip = ''
if (-not $TestNoVulkan) { try { $chip = [SkyfallVulkan]::Find() } catch { $chip = '' } }
if (-not $chip) { Stop-Here "No graphics driver with Vulkan 1.3 was found.`nInstall the newest driver from the maker of your graphics chip (Intel, AMD or NVIDIA), then start again." }
elseif ($DryRun) { Write-Output "ok: Vulkan 1.3 on $chip" }

# ---- memory ----
function Get-FreeGB { if ($TestFreeGB -ge 0) { $TestFreeGB } else { (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB } }
$free = Get-FreeGB
if ($free -lt $needFreeGB) {
  if (-not (Ask ("Only {0:0.0} GB of memory are free. The game needs about {1}.`nClose the browser and other programs first.`n`nStart anyway?" -f $free, $needFreeGB))) { exit }
} elseif ($DryRun) { Write-Output ('ok: {0:0.0} GB of memory are free' -f $free) }

# ---- what this download cannot bring along ----
$tables = @((Join-Path $data 'bcpack-tables.bin'), (Join-Path $app 'bcpack-tables.bin')) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if ($tables) { if ($DryRun) { Write-Output "ok: BCPack tables: $tables" } }
elseif (-not (Ask "The tables file for BCPack textures is not there (data\bcpack-tables.bin). It is not part of SKYFALL. Without it, textures packed that way cannot be read and the game may not get far.`n`nStart anyway?")) { exit }
$build = Get-Content -LiteralPath (Join-Path $app 'build.json') -Raw | ConvertFrom-Json
if (-not $build.savesBeside -and -not (Ask "This build cannot keep your progress in the SKYFALL folder yet: what you play may be lost when you close it.`n`nStart anyway?")) { exit }

if ($DryRun) { Write-Output "$($build.name), build $($build.program): $(if ($script:problems) { "$($script:problems) problem(s)" } else { 'ready to start' }). Nothing was started."; exit $(if ($script:problems) { 1 } else { 0 }) }

# ---- the settings of the program: low graphics, the way it was tested ----
Get-ChildItem Env: | Where-Object Name -like 'GDK_*' | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$run = Join-Path $data ('logs\' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
foreach ($d in $run, (Join-Path $data 'cache'), (Join-Path $data 'saves')) { [void][IO.Directory]::CreateDirectory($d) }
Get-ChildItem (Join-Path $data 'logs') -Directory | Sort-Object Name -Descending | Select-Object -Skip 3 | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue   # the last three logs are kept
@'
GDK_PLAY_MODE=1
GDK_HOST=vulkan
GDK_OFFLINE_USER=1
GDK_LOCAL_SAVES=1
GDK_CONSOLE_MODE=s
GDK_STRICT_1080P=1
GDK_PRESENT=1
GDK_PRESENT_SIZE=1080p
GDK_PRESENT_ASYNC=1
GDK_REPLAY_INTERNAL_RES=1080p
GDK_UPSCALER=light
GDK_REPLAY_FAST=1
GDK_REPLAY_THREAD=1
GDK_REPLAY_TITLE_TEXTURES=1
GDK_REPLAY_SRGB_TARGETS=1
GDK_REPLAY_R9G9B9E5=1
GDK_REPLAY_STRIPS=1
GDK_REPLAY_MIXED_INTERP=1
GDK_REPLAY_PROFILE=1
GDK_SRV_SRGB=1
GDK_MASKED_UNIFORM_WRITES=1
GDK_QUEUE31_MAP=1
GDK_COMPUTE_EXEC=1
GDK_COMPUTE_IMAGES=1
GDK_GPUVA_LAZY=1
GDK_GPUVA_MIRROR=1
GDK_GPUVA_RECORD_ONLY=0
GDK_EXEC_BIG_HEADROOM_MB=2500
GDK_EXEC_THROTTLE_MS=0
GDK_DRAW_THROTTLE_PCT=15
GDK_INFLIGHT_BATCHES=4
GDK_OVERLAP=1
GDK_START_EARLY_MS=1
GDK_RECORD_THREAD=1
GDK_DEEP_BATCHES=32
GDK_MESH_COUNTS_GPU=1
GDK_DRAW_COUNTS_GPU=1
GDK_FRAME_EVENT_INTERVAL=1
GDK_TIMESTAMP_WRITES=gpu
GDK_TEXTURE_CACHE_MB=640
GDK_TEXTURE_SPARE_MB=0
GDK_TEST_MEM_CAP_MB=6144
GDK_TREE_MEND=1
GDK_OWN_CORE=0
GDK_DSTORAGE_LOW_PRIORITY=0
GDK_PROBE_FROM=500
GDK_BATCH_TRAIL=1
GDK_CAUSAL_TRACE=1
GDK_DISPATCH_CAPTURES=0
GDK_CAPTURE_PRESENTED=0
GDK_SCREEN_STATE=0
'@ -split '\r?\n' | Where-Object { $_ } | ForEach-Object { $k, $v = $_ -split '=', 2; Set-Item "Env:$k" $v }
$env:GDK_STORE_ROOT = Join-Path $data 'cache'
$env:GDK_SAVES_ROOT = Join-Path $data 'saves'
$env:GDK_CAPTURE_DIR = $run
$env:VULKAN_SDK = Join-Path $app 'tools'   # the shader compiler of this download, not one that may be installed
if ($tables) { $env:GDK_BCPACK_TABLES = $tables }

$ini = Join-Path $run 'run.ini'
$folder = $settings.game.TrimEnd('\')
[IO.File]::WriteAllLines($ini, @('[game]', "executable = $exe", "root = $folder", 'args =', '', '[loader]', "search_paths = $folder", 'unresolved = stub_log', 'log_level = info',
  "log_file = $(Join-Path $run 'skyfall.log')", "report_file = $(Join-Path $run 'imports.txt')", 'force_relocate = false', '', '[routes]'), (New-Object Text.UTF8Encoding($false)))

# ---- start; the start picture stands until the game's window is there ----
Add-Type -Path (Join-Path $app 'GdkJob.cs')
$limit = [uint64]([double]$settings.memoryGB * 1GB)
[GdkJob]::Enter($limit, $limit)   # the game cannot take more memory than this, and ends when this script ends
$picture = [Drawing.Image]::FromFile((Join-Path $app 'skyfall-start.png'))
$form = New-Object Windows.Forms.Form -Property @{ FormBorderStyle = 'None'; StartPosition = 'CenterScreen'; ClientSize = $picture.Size; BackgroundImage = $picture; BackColor = 'Black'; TopMost = $true; ShowInTaskbar = $false }
$form.Show(); [Windows.Forms.Application]::DoEvents()
$began = Get-Date; $why = ''
$game_ = Start-Process -FilePath (Join-Path $app 'gdkcompat.exe') -ArgumentList 'run', '--config', "`"$ini`"" -WorkingDirectory $app -PassThru -NoNewWindow -RedirectStandardError (Join-Path $run 'errors.txt') -RedirectStandardOutput (Join-Path $run 'output.txt')
$null = $game_.Handle
while (-not $game_.HasExited) {
  if ($form) {
    [Windows.Forms.Application]::DoEvents()
    $p = Get-Process gdkhost -ErrorAction SilentlyContinue | Select-Object -First 1
    if (($p -and $p.MainWindowHandle -ne 0) -or ((Get-Date) - $began).TotalSeconds -gt 60) { $form.Close(); $form = $null }
    Start-Sleep -Milliseconds 100; continue
  }
  if ($game_.WaitForExit(2000)) { break }
  if ((Get-FreeGB) -lt 2.5) {
    $why = 'the memory of this computer was nearly used up'
    Get-Process gdkhost, gdkcompat -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$app\*" } | Stop-Process -Force -ErrorAction SilentlyContinue
  }
}
if ($form) { $form.Close() }
$game_.WaitForExit()
Remove-Item (Join-Path $run 'errors.txt') -ErrorAction SilentlyContinue   # the same lines as skyfall.log
if ($game_.ExitCode -ne 0) {
  if (-not $why) { $why = 'it stopped with code 0x{0:X8}' -f $game_.ExitCode }
  Tell ("The game ended by itself after {0} minutes: {1}.`n`nWhat the game had saved is kept. The log is in:`n{2}" -f [math]::Round(((Get-Date) - $began).TotalMinutes), $why, $run)
}
