@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Installs iDows: double-click it. What it does is in PowerShell, below, with comments.
setlocal
set "IDOWS_SETUP=%~f0"
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "$t = [IO.File]::ReadAllText($env:IDOWS_SETUP, [Text.Encoding]::UTF8); & ([scriptblock]::Create($t.Substring($t.IndexOf('#PS' + '#'))))"
set "RESULT=%errorlevel%"
if not defined IDOWS_SETUP_TEST pause
exit /b %RESULT%
#PS#
# Makes a Linux of its own in WSL, named iDows, installs iDows in it with its own scripts, and puts
# shortcuts on the desktop and in the Start menu. Run again it goes on where it stopped, and where
# iDows is installed already, also by hand in another Ubuntu, it only makes the shortcuts.
#   IDOWS_SETUP_TEST=1    no firmware, no building, no questions (.github/workflows/windows.yml)
#   IDOWS_SETUP_BRANCH    the branch to install in place of main
$ErrorActionPreference = 'Stop'
$env:WSL_UTF8 = '1'
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }
$Test = [bool]$env:IDOWS_SETUP_TEST
$Branch = if ($env:IDOWS_SETUP_BRANCH) { $env:IDOWS_SETUP_BRANCH } else { 'main' }
$Repo = 'https://github.com/minjoon5/iDows'
$Name = 'iDows'
$User = 'idows'
$Dir = Join-Path $env:LOCALAPPDATA 'iDows'
$Korean = (Get-UICulture).Name -like 'ko*'

function Say($ko, $en) { Write-Host ''; Write-Host $(if ($Korean) { $ko } else { $en }) -ForegroundColor Cyan }
function Stop-Setup($ko, $en) {
    Write-Host ''; Write-Host $(if ($Korean) { $ko } else { $en }) -ForegroundColor Red
    exit 1
}
# wsl.exe with its output on the screen, and what it exits with; or its output as lines.
# (Windows' PowerShell takes any word on a program's standard error for a failure under 'Stop', and
# loses double quotes in arguments: none are used here.)
function Invoke-Wsl([string[]]$Words) {
    $ErrorActionPreference = 'Continue'
    & wsl.exe $Words | Out-Host
    $script:Code = $LASTEXITCODE
}
function Read-Wsl([string[]]$Words) {
    $ErrorActionPreference = 'Continue'
    $lines = & wsl.exe $Words 2>$null
    $script:Code = $LASTEXITCODE
    @($lines | ForEach-Object { "$_".Replace("`0", '').Trim() } | Where-Object { $_ })
}
function Get-WslVersion {
    $lines = Read-Wsl @('--version')
    if ($script:Code -eq 0 -and "$($lines | Select-Object -First 1)" -match '(\d+\.\d+\.\d+)') { [version]$Matches[1] }
}

New-Item -ItemType Directory -Force $Dir | Out-Null
$Saved = Join-Path $Dir 'iDows-Setup.cmd'
if ($env:IDOWS_SETUP -and $env:IDOWS_SETUP -ne $Saved) { Copy-Item -Force -LiteralPath $env:IDOWS_SETUP $Saved }

# --- the PC
if ([Environment]::OSVersion.Version.Build -lt 22000) {
    Stop-Setup 'Windows 11이 필요합니다.' 'iDows needs Windows 11.'
}
if ($env:PROCESSOR_ARCHITECTURE -ne 'AMD64') {
    Stop-Setup 'x86-64(인텔, AMD) 프로세서가 필요합니다.' 'iDows needs an x86-64 processor.'
}

# --- WSL
$Version = Get-WslVersion
if (-not $Version) {
    Say 'WSL을 설치합니다. 관리자 권한을 묻는 창에서 [예]를 눌러 주세요.' `
        'Installing WSL. Windows asks for an administrator''s permission.'
    try { $p = Start-Process wsl.exe -ArgumentList '--install --no-distribution' -Verb RunAs -Wait -PassThru }
    catch { Stop-Setup 'WSL을 설치하지 못했습니다. 관리자 권한이 필요합니다.' 'WSL was not installed: it needs an administrator''s permission.' }
    if ($p.ExitCode -notin 0, 3010) {
        Stop-Setup "WSL을 설치하지 못했습니다(오류 $($p.ExitCode)). BIOS에서 가상화가 켜져 있는지, 인터넷이 되는지 확인해 주세요." `
            "WSL was not installed (error $($p.ExitCode)). Is virtualization on in the BIOS, and is there a network?"
    }
    # (its virtual machine is there after a restart only)
    New-ItemProperty -Force -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\RunOnce' -Name 'iDowsSetup' `
        -Value "cmd.exe /c `"`"$Saved`"`"" | Out-Null
    Say 'Windows를 다시 시작해 주세요. 로그인하면 설치가 저절로 이어집니다.' `
        'Restart Windows. The installation goes on by itself once you sign in.'
    if (-not $Test -and (Read-Host $(if ($Korean) { '지금 다시 시작할까요? 열어 둔 파일은 먼저 저장하세요 (y/n)' } else { 'Restart now? Save your files first (y/n)' })) -eq 'y') {
        shutdown.exe /r /t 5
    }
    exit 0
}
if ($Version -lt [version]'2.4.4') {
    Say 'WSL을 업데이트합니다.' 'Updating WSL.'
    Invoke-Wsl @('--update')
    $Version = Get-WslVersion
    if ($Version -lt [version]'2.4.4') {
        Stop-Setup "WSL이 너무 오래되었습니다($Version). Windows 업데이트 뒤에 다시 실행해 주세요." `
            "WSL is too old ($Version). Update Windows, then run this again."
    }
}

# --- a Linux with iDows in it
$Ready = 'cd ~/iDows 2>/dev/null && test -x scripts/boot.sh && test -f work/local/root/.system-volume'
$Distros = Read-Wsl @('--list', '--quiet')
$Distro = $null
$As = @()
if ($Distros -contains $Name) {
    $Distro = $Name
} else {
    foreach ($d in $Distros) {
        if ($d -notlike 'Ubuntu*') { continue }
        Read-Wsl @('-d', $d, '-e', 'sh', '-c', $Ready) | Out-Null
        if ($script:Code -eq 0) { $Distro = $d; break }
    }
}
if ($Distro -and $Distro -ne $Name) {
    Say "$Distro 에 설치된 iDows를 찾았습니다. 그것을 그대로 씁니다." "Found the iDows in $Distro, and uses that."
    Read-Wsl @('-d', $Distro, '-e', 'sh', '-c', 'test -x ~/iDows/scripts/launch.sh') | Out-Null
    if ($script:Code -ne 0) {
        Stop-Setup '설치된 iDows가 오래되었습니다. iDows 폴더에서 git pull 과 scripts/setup-gpu.sh 를 실행한 뒤 다시 실행해 주세요.' `
            'That iDows is old: run git pull and scripts/setup-gpu.sh in its folder, then this again.'
    }
} else {
    $As = @('-u', $User)
    if (-not $Distro) {
        $free = [math]::Floor((Get-PSDrive $env:LOCALAPPDATA.Substring(0, 1)).Free / 1GB)
        if ($free -lt 60 -and -not $Test) {
            Stop-Setup "디스크 공간이 60 GB 필요한데 $free GB 남아 있습니다." "iDows needs 60 GB of free disk, and there are $free GB."
        }
        Say '1/4  iDows용 리눅스를 만듭니다. (이미 쓰는 우분투는 건드리지 않습니다)' '1/4  Making a Linux for iDows. (Others stay as they are.)'
        Invoke-Wsl @('--install', '-d', 'Ubuntu-24.04', '--name', $Name, '--no-launch')
        if ($script:Code -ne 0) {
            Stop-Setup '리눅스를 만들지 못했습니다. 위의 내용을 확인해 주세요. WSL을 막 설치했다면 Windows를 다시 시작한 뒤 다시 실행해 주세요.' `
                'The Linux was not made (above). If WSL has just been installed, restart Windows and run this again.'
        }
        $Distro = $Name
    }
    # Its user, with no password: root's work goes through wsl.exe (scripts/root.sh).
    Invoke-Wsl @('-d', $Distro, '-u', 'root', '--cd', '/', '-e', 'sh', '-c',
        "id $User >/dev/null 2>&1 || useradd -m -s /bin/bash $User; grep -q '^\[user\]' /etc/wsl.conf 2>/dev/null || printf '\n[user]\ndefault=$User\n' >> /etc/wsl.conf")
    if ($script:Code -ne 0) { Stop-Setup '사용자를 만들지 못했습니다.' 'The user was not made.' }

    Say '2/4  iDows를 내려받습니다.' '2/4  Downloading iDows.'
    Invoke-Wsl @('-d', $Distro, '-u', 'root', '--cd', '/', '-e', 'sh', '-c',
        'command -v git >/dev/null || { apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y git; }')
    # (one that is there may be half installed: it goes on with the newest)
    Invoke-Wsl (@('-d', $Distro) + $As + @('-e', 'sh', '-c',
        "cd; if [ -d iDows/.git ]; then cd iDows && git pull --ff-only origin $Branch; else rm -rf iDows.new && git clone --branch $Branch $Repo iDows.new && mv iDows.new iDows; fi"))
    if ($script:Code -ne 0) { Stop-Setup 'iDows를 내려받지 못했습니다. 인터넷을 확인하고 다시 실행해 주세요.' 'iDows was not downloaded. Check the network and run this again.' }

    if (-not $Test) {
        # The PC stays awake for as long as this runs.
        Add-Type -Namespace IDows -Name Power -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags);'
        [IDows.Power]::SetThreadExecutionState([uint32]2147483649) | Out-Null
        Say '3/4  빌드하고 Apple에서 iOS를 내려받습니다(11 GB). 오래 걸리니 이 창을 닫지 마세요.' `
            '3/4  Building, and downloading iOS from Apple (11 GB). This takes long: leave this window open.'
        Invoke-Wsl (@('-d', $Distro) + $As + @('-e', 'bash', '-lc', 'cd ~/iDows && scripts/setup.sh'))
        if ($script:Code -ne 0) { Stop-Setup '설치가 중간에 멈췄습니다. 다시 실행하면 이어서 합니다.' 'The installation stopped (above). Run this again to go on.' }
        Say '4/4  그래픽 가속을 준비합니다.' '4/4  Preparing the graphics.'
        Invoke-Wsl (@('-d', $Distro) + $As + @('-e', 'bash', '-lc', 'cd ~/iDows && scripts/setup-gpu.sh'))
        if ($script:Code -ne 0) { Stop-Setup '그래픽 가속을 준비하지 못했습니다. 다시 실행하면 이어서 합니다.' 'The graphics were not prepared (above). Run this again to go on.' }
    }
}

# --- the shortcuts. wslg.exe is wsl.exe without a console's window
# (and does not take -e).
$Linux = "$(Read-Wsl (@('-d', $Distro) + $As + @('-e', 'sh', '-c', 'cd ~/iDows && pwd')) | Select-Object -Last 1)"
if (-not $Linux.StartsWith('/')) { Stop-Setup '설치한 폴더를 찾지 못했습니다.' 'The installed folder was not found.' }
$Icon = Join-Path $Dir 'iDows.ico'
Copy-Item -Force -LiteralPath ("\\wsl.localhost\$Distro" + $Linux.Replace('/', '\') + '\windows\iDows.ico') $Icon
$Wslg = @("$env:ProgramFiles\WSL\wslg.exe", "$env:SystemRoot\System32\wslg.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $Wslg) { Stop-Setup 'wslg.exe가 없습니다. wsl --update 를 실행한 뒤 다시 실행해 주세요.' 'There is no wslg.exe: run wsl --update, then this again.' }
$Where = (@('-d', $Distro) + $As + @('--cd', "`"$Linux`"")) -join ' '
$Shell = New-Object -ComObject WScript.Shell
function New-Shortcut($Folder, $Title, $Target, $Words) {
    $s = $Shell.CreateShortcut((Join-Path $Folder "$Title.lnk"))
    $s.TargetPath = $Target
    $s.Arguments = $Words
    $s.WorkingDirectory = $Dir
    $s.IconLocation = $Icon
    $s.Save()
}
$Menu = Join-Path ([Environment]::GetFolderPath('Programs')) 'iDows'
New-Item -ItemType Directory -Force $Menu | Out-Null
foreach ($folder in [Environment]::GetFolderPath('Desktop'), $Menu) {
    New-Shortcut $folder 'iDows' $Wslg "$Where -- scripts/launch.sh"
}
New-Shortcut $Menu $(if ($Korean) { 'iDows 업데이트' } else { 'Update iDows' }) "$env:SystemRoot\System32\cmd.exe" `
    "/c wsl.exe $Where -e bash -lc scripts/update.sh & pause"

Say '설치가 끝났습니다. 바탕 화면이나 시작 메뉴의 iDows를 누르면 켜집니다. 처음 켤 때는 몇 분 걸립니다.' `
    'Done. iDows on the desktop or in the Start menu starts it. The first start takes some minutes.'
if (-not $Test -and (Read-Host $(if ($Korean) { '지금 켤까요? (y/n)' } else { 'Start it now? (y/n)' })) -eq 'y') {
    Start-Process (Join-Path $Menu 'iDows.lnk')
}
exit 0
