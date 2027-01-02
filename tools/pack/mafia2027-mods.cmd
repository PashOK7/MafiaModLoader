@echo off
setlocal EnableExtensions DisableDelayedExpansion
rem Portable entry point for the unpacked Mafia 2027 Mods distribution.
rem Use the engine's private renderer setting. The stock launcher is unchanged.
rem Let Windows PowerShell locate its own built-in modules when started from pwsh.
set "PSModulePath="
set "MML_CHECK_ONLY="
if /i "%~1"=="--check" set "MML_CHECK_ONLY=1"
pushd "%~dp0" || exit /b 1
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -NonInteractive -Command ^
  "$ErrorActionPreference='Stop';" ^
  "function CheckFile($path,$hash) {" ^
  "  if ($hash -notmatch '^[0-9a-f]{64}$' -or (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash -ne $hash) { throw ('Wrong version: '+$path) }" ^
  "};" ^
  "$base=[Environment]::CurrentDirectory; $folder=$base;" ^
  "if ((Split-Path -Leaf $base) -eq 'MML64' -and ![IO.File]::Exists((Join-Path $base 'Mafia64ModsGame.exe'))) { $folder=Split-Path -Parent $base };" ^
  "$root=$folder;" ^
  "if (![IO.File]::Exists((Join-Path $root 'A1.dta'))) { $root=Split-Path -Parent $folder };" ^
  "if (!$root -or ![IO.File]::Exists((Join-Path $root 'A1.dta'))) { throw 'Missing A1.dta' };" ^
  "$game='Mafia64ModsGame.exe'; $exe=Join-Path $folder $game;" ^
  "if (![IO.File]::Exists($exe)) { throw ('Missing '+$exe) };" ^
  "$env:MAFIA_RE_ROOT=$root; $env:MAFIA_RE_MODS='1'; $env:MAFIA_RE_VANILLA=$null;" ^
  "$env:DXVK_LOG_PATH=$folder; $env:DXVK_CONFIG_FILE=$null;" ^
  "$env:MML_ENGINE_START=$null; $env:MML_HF1_LOAD=$null; $env:MML_ENGINE_BACKGROUND=$null;" ^
  "$env:MML_HF1_STATE=$null; $env:MML_HF1_TRACE=$null; $env:MML_LOAD_INDEX=$null;" ^
  "$env:MML_HF1_NATIVE_CLOCK=$null; $env:MAFIA_RE_FULLSCREEN=$null;" ^
  "$mml=Join-Path $base 'mml';" ^
  "if (Test-Path -LiteralPath $mml) {" ^
  "  $manifest=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $mml 'engine.json') | ConvertFrom-Json;" ^
  "  if ($manifest.schema -ne 1 -or $manifest.build -ne 'mafia-re-x64' -or $manifest.discovery.modules.game -ne $game) { throw 'Wrong mml/engine.json for this game' };" ^
  "  $images=$manifest.discovery.images; if (!$images.$game) { throw 'Game identity missing' };" ^
  "  foreach ($img in $images.psobject.Properties) {" ^
  "    if ($img.Name -notmatch '^[a-z0-9_.-]+\.(exe|dll)$') { throw 'Invalid image name' };" ^
  "    CheckFile (Join-Path $folder $img.Name) $img.Value" ^
  "  };" ^
  "  $runtime=Join-Path $mml 'runtime\mafia-re-x64';" ^
  "  foreach ($name in 'MmlEngine.dll','MmlD3D8.dll','MmlD3D9.dll') { CheckFile (Join-Path $runtime $name) $manifest.files.$name };" ^
  "  $env:MAFIA_RE_D3D8_X64=Join-Path $runtime 'MmlD3D8.dll';" ^
  "  $settings=Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $mml 'launcher.json') | ConvertFrom-Json;" ^
  "  if ($settings.loose_files -isnot [bool] -or $settings.preload_archives -isnot [bool]) { throw 'Invalid launcher.json switches' };" ^
  "  if (!$settings.loose_files) { $env:MAFIA_RE_MODS=$null };" ^
  "  if (!$settings.preload_archives) { $env:MML_HF1_LOAD='no-preload' };" ^
  "  if ($null -ne $settings.profile) {" ^
  "    $p=$settings.profile; if (($p -isnot [int] -and $p -isnot [long]) -or $p -lt 0 -or $p -gt 999) { throw 'Invalid profile number' };" ^
  "    $env:MML_ENGINE_START=ConvertTo-Json -Compress -InputObject @{go='menu';profile=$p;skip_logos=$true}" ^
  "  }" ^
  "} else {" ^
  "  $env:MAFIA_RE_D3D8_X64=Join-Path $folder 'm648.dll';" ^
  "  CheckFile $env:MAFIA_RE_D3D8_X64 'cb6c48f5020b298af027f458e9faee12be9e7eed51ef8115a7b3009e24e2ffc3';" ^
  "  CheckFile (Join-Path $folder 'm649.dll') 'cc97c35c130bf277dae375759fbe1b5bd1e965395ce57d1570f99ef9eec88fd5';" ^
  "  $env:DXVK_CONFIG_FILE=Join-Path $folder 'Mafia64-DXVK.conf';" ^
  "};" ^
  "if ($env:MML_CHECK_ONLY) { Write-Output $env:MAFIA_RE_D3D8_X64; exit 0 };" ^
  "foreach ($other in (Get-Process -Name 'Mafia64ModsGame' -ErrorAction SilentlyContinue)) { if ($other.Path -eq $exe) { throw 'This game is already running.' } };" ^
  "$start=New-Object System.Diagnostics.ProcessStartInfo;" ^
  "$start.FileName=$exe; $start.WorkingDirectory=$folder; $start.Arguments='--steam-menu'; $start.UseShellExecute=$false;" ^
  "$child=[Diagnostics.Process]::Start($start);" ^
  "if ($child.WaitForExit(400)) { throw ('Game exited during startup: '+$child.ExitCode) }"
set "result=%errorlevel%"
popd
if not "%result%"=="0" if not defined MML_CHECK_ONLY pause
exit /b %result%
