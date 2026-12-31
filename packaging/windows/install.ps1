# Installs Redeye for the current user: no administrator rights, nothing outside the profile.
#
#   Right-click install.cmd and choose Open, or:
#   powershell -ExecutionPolicy Bypass -File install.ps1
#   powershell -ExecutionPolicy Bypass -File install.ps1 -Uninstall
#
# It copies redeye.exe (command line) and RedeyeApp.exe (the tray app) to
# %LocalAppData%\Programs\Redeye, adds that folder to your PATH, puts Redeye in the Start menu,
# opens redeye:// links (area, scroll, history and markup of the clipboard; nothing else) with it,
# and lists it under Settings > Apps > Installed apps, where it can be removed again.
# Installed this way, Redeye updates itself. Your settings are never touched.
param(
    [switch]$Uninstall,
    [switch]$NoStart,
    [string]$Dir = (Join-Path $env:LOCALAPPDATA "Programs\Redeye"),
    [string]$Name = "Redeye"          # the Start menu and Installed apps name (tests use another)
)
$ErrorActionPreference = "Stop"
$startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\$Name.lnk"
$uninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\$Name"
$linkKey = "HKCU:\Software\Classes\redeye"
$runKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"

function Stop-Installed {
    Get-CimInstance Win32_Process -Filter "Name = 'RedeyeApp.exe' OR Name = 'redeye.exe'" |
        Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($Dir, [StringComparison]::OrdinalIgnoreCase) } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
}

function Set-UserPath([bool]$present) {
    # Read and written as it is stored: entries such as %USERPROFILE%\bin must stay that way.
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey("Environment")
    $stored = [string]$key.GetValue("Path", "", [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
    $parts = @(($stored -split ";") | Where-Object { $_ -ne "" })
    $has = $parts | Where-Object { $_.TrimEnd("\") -ieq $Dir.TrimEnd("\") }
    if ($present -and -not $has) { $parts += $Dir }
    elseif (-not $present -and $has) { $parts = @($parts | Where-Object { $_.TrimEnd("\") -ine $Dir.TrimEnd("\") }) }
    else { $key.Close(); return }
    $key.SetValue("Path", ($parts -join ";"), [Microsoft.Win32.RegistryValueKind]::ExpandString)
    $key.Close()
    # Setting any variable this way tells the running programs that the environment changed.
    [Environment]::SetEnvironmentVariable("RedeyeInstall", $null, "User")
}

if ($Uninstall) {
    # Only what Redeye put there, by name: -Dir can be any folder, or one that was mistyped.
    $ours = "redeye.exe", "RedeyeApp.exe", "install.ps1", "redeye.exe.old", "RedeyeApp.exe.old" | ForEach-Object { "$Dir\$_" }
    if (-not ($ours | Where-Object { Test-Path -LiteralPath $_ })) { throw "install.ps1: Redeye is not in $Dir, so nothing was removed" }
    Stop-Installed
    # Start at sign-in, when it points at this copy.
    $run = (Get-ItemProperty -Path $runKey -Name "Redeye" -ErrorAction SilentlyContinue).Redeye
    if ($run -and $run.ToLower().Contains($Dir.ToLower())) { Remove-ItemProperty -Path $runKey -Name "Redeye" -ErrorAction SilentlyContinue }
    # redeye:// links, when they open this copy.
    $open = (Get-ItemProperty -Path "$linkKey\shell\open\command" -ErrorAction SilentlyContinue)."(default)"
    if ($open -and $open.ToLower().Contains($Dir.ToLower())) { Remove-Item $linkKey -Recurse -ErrorAction SilentlyContinue }
    Remove-Item $startMenu -ErrorAction SilentlyContinue
    Remove-Item $uninstallKey -Recurse -ErrorAction SilentlyContinue
    Set-UserPath $false
    # This script may be running from the folder it removes: let a detached command finish the job. The
    # folder goes too when nothing else is in it.
    $files = ($ours | ForEach-Object { "`"$_`"" }) -join " "
    Start-Process -FilePath "$env:SystemRoot\System32\cmd.exe" -WindowStyle Hidden `
        -ArgumentList "/c", "ping -n 3 127.0.0.1 >nul & del /f /q $files & rmdir /s /q `"$Dir\.update`" & rmdir `"$Dir`""
    Write-Output "Redeye is removed. Your settings in $env:USERPROFILE\.config\redeye were kept."
    exit 0
}

$from = $PSScriptRoot
foreach ($f in "redeye.exe", "RedeyeApp.exe") {
    if (-not (Test-Path (Join-Path $from $f))) { throw "install.ps1: $f is not next to this script" }
}
Stop-Installed
New-Item -ItemType Directory -Force $Dir | Out-Null
foreach ($f in "redeye.exe", "RedeyeApp.exe", "install.ps1") {
    if ((Join-Path $from $f) -ine (Join-Path $Dir $f)) { Copy-Item (Join-Path $from $f) (Join-Path $Dir $f) -Force }
    # Files unpacked from a downloaded zip carry a "from the internet" mark.
    Unblock-File (Join-Path $Dir $f) -ErrorAction SilentlyContinue
}
Set-UserPath $true

$shell = New-Object -ComObject WScript.Shell
$link = $shell.CreateShortcut($startMenu)
$link.TargetPath = Join-Path $Dir "RedeyeApp.exe"
$link.WorkingDirectory = $Dir
$link.Description = "Screenshots, without accounts"
$link.Save()

# redeye:// links, for launchers. A copy installed under another name (a test) leaves them alone.
if ($Name -eq "Redeye") {
    New-Item -Path "$linkKey\shell\open\command" -Force | Out-Null
    Set-ItemProperty -Path $linkKey -Name "(default)" -Value "URL:Redeye"
    Set-ItemProperty -Path $linkKey -Name "URL Protocol" -Value ""
    Set-ItemProperty -Path "$linkKey\shell\open\command" -Name "(default)" -Value "`"$(Join-Path $Dir 'RedeyeApp.exe')`" `"%1`""
}

$version = ((& (Join-Path $Dir "redeye.exe") version) -replace "^redeye\s+", "").Trim()
$size = [int](((Get-ChildItem $Dir -File | Measure-Object Length -Sum).Sum) / 1KB)
$remove = "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$(Join-Path $Dir 'install.ps1')`" -Uninstall -Dir `"$Dir`" -Name `"$Name`""
New-Item -Path $uninstallKey -Force | Out-Null
Set-ItemProperty -Path $uninstallKey -Name "DisplayName" -Value $Name
Set-ItemProperty -Path $uninstallKey -Name "DisplayVersion" -Value $version
Set-ItemProperty -Path $uninstallKey -Name "Publisher" -Value "Ismael Arenzana"
Set-ItemProperty -Path $uninstallKey -Name "URLInfoAbout" -Value "https://github.com/arenzana/redeye"
Set-ItemProperty -Path $uninstallKey -Name "InstallLocation" -Value $Dir
Set-ItemProperty -Path $uninstallKey -Name "DisplayIcon" -Value (Join-Path $Dir "RedeyeApp.exe")
Set-ItemProperty -Path $uninstallKey -Name "UninstallString" -Value $remove
Set-ItemProperty -Path $uninstallKey -Name "QuietUninstallString" -Value $remove
Set-ItemProperty -Path $uninstallKey -Name "NoModify" -Value 1 -Type DWord
Set-ItemProperty -Path $uninstallKey -Name "NoRepair" -Value 1 -Type DWord
Set-ItemProperty -Path $uninstallKey -Name "EstimatedSize" -Value $size -Type DWord

if (-not $NoStart) { Start-Process -FilePath (Join-Path $Dir "RedeyeApp.exe") }
Write-Output "Redeye $version is installed in $Dir. Open a new terminal to use the redeye command."
