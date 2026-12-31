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
$Dir = [IO.Path]::GetFullPath($Dir).TrimEnd("\")
$programs = "redeye.exe", "RedeyeApp.exe"
$startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\$Name.lnk"
$uninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\$Name"
$linkKey = "HKCU:\Software\Classes\redeye"
$runKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"

function Stop-Installed {
    Get-CimInstance Win32_Process -Filter "Name = 'RedeyeApp.exe' OR Name = 'redeye.exe'" |
        Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith("$Dir\", [StringComparison]::OrdinalIgnoreCase) } |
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

# Deletes a file or a work folder of ours. A program that just ended is still held for a moment.
function Remove-Ours([string]$path) {
    for ($i = 0; ; $i++) {
        try {
            if ([IO.File]::Exists($path)) { [IO.File]::Delete($path) }
            elseif ([IO.Directory]::Exists($path)) { [IO.Directory]::Delete($path, $true) }
            return
        } catch { if ($i -ge 20) { throw }; Start-Sleep -Milliseconds 250 }
    }
}

if ($Uninstall) {
    Stop-Installed
    # Only what Redeye put there, by name: -Dir can be any folder. This script goes last, so that a removal
    # that did not work can be tried again from Settings > Apps.
    foreach ($f in ".update", ".install", "redeye.exe.old", "RedeyeApp.exe.old", "install.ps1.old", "RedeyeApp.exe", "redeye.exe", "install.ps1") {
        try { Remove-Ours (Join-Path $Dir $f) } catch { throw "Redeye could not be removed: $(Join-Path $Dir $f) is in use. Close what uses it and try again." }
    }
    # Start at sign-in, when it points at this copy.
    $run = (Get-ItemProperty -Path $runKey -Name "Redeye" -ErrorAction SilentlyContinue).Redeye
    if ($run -and $run.ToLower().Contains("$Dir\".ToLower())) { Remove-ItemProperty -Path $runKey -Name "Redeye" -ErrorAction SilentlyContinue }
    # redeye:// links, when they open this copy.
    $open = (Get-ItemProperty -Path "$linkKey\shell\open\command" -ErrorAction SilentlyContinue)."(default)"
    if ($open -and $open.ToLower().Contains("$Dir\".ToLower())) { Remove-Item $linkKey -Recurse -ErrorAction SilentlyContinue }
    Remove-Item $startMenu -ErrorAction SilentlyContinue
    Remove-Item $uninstallKey -Recurse -ErrorAction SilentlyContinue
    Set-UserPath $false
    # The folder goes too when nothing else is in it.
    try { [IO.Directory]::Delete($Dir) } catch { }
    Write-Output "Redeye is removed. Your settings in $env:USERPROFILE\.config\redeye were kept."
    exit 0
}

$from = $PSScriptRoot
foreach ($f in $programs) {
    if (-not (Test-Path -LiteralPath (Join-Path $from $f))) { throw "install.ps1: $f is not next to this script" }
}
New-Item -ItemType Directory -Force $Dir | Out-Null
if ($from.TrimEnd("\") -ine $Dir) {
    # First beside the old programs, checked there, and only then in their place: a full disk or a file in
    # use leaves the copy that worked.
    $new = Join-Path $Dir ".install"
    Remove-Ours $new
    New-Item -ItemType Directory $new | Out-Null
    try {
        foreach ($f in $programs + "install.ps1") {
            [IO.File]::Copy((Join-Path $from $f), (Join-Path $new $f))
            # Files unpacked from a downloaded zip carry a "from the internet" mark.
            Unblock-File -LiteralPath (Join-Path $new $f) -ErrorAction SilentlyContinue
        }
        $says = try { "$(& (Join-Path $new 'redeye.exe') version)" } catch { "" }
        $app = [Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $new "RedeyeApp.exe")).ProductVersion
        if ($says -notmatch "^redeye \d+\." -or -not $app) { throw "install.ps1: the new programs do not run, so nothing was changed" }
        $was = @(Get-CimInstance Win32_Process -Filter "Name = 'RedeyeApp.exe'" | Where-Object { $_.ExecutablePath -ieq (Join-Path $Dir "RedeyeApp.exe") }).Count
        Stop-Installed
        $done = @()
        try {
            foreach ($f in $programs + "install.ps1") {
                $to = Join-Path $Dir $f
                Remove-Ours "$to.old"
                $had = Test-Path -LiteralPath $to
                for ($i = 0; $had; $i++) {
                    try { [IO.File]::Move($to, "$to.old"); break } catch { if ($i -ge 20) { throw }; Start-Sleep -Milliseconds 250 }
                }
                $done += , @($to, $had)
                [IO.File]::Move((Join-Path $new $f), $to)
            }
        } catch {
            $why = $_
            foreach ($d in $done) {
                if ([IO.File]::Exists($d[0])) { [IO.File]::Delete($d[0]) }
                if ($d[1]) { [IO.File]::Move("$($d[0]).old", $d[0]) }
            }
            if ($was) { Start-Process -FilePath (Join-Path $Dir "RedeyeApp.exe") }
            throw "install.ps1: the programs could not be replaced, so the old ones are back ($why)"
        }
        foreach ($d in $done) { try { Remove-Ours "$($d[0]).old" } catch { } }      # else Redeye does it when it starts
    } finally { try { Remove-Ours $new } catch { } }
} else { Stop-Installed }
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
