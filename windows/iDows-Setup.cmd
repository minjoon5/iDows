@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Installs iDows: double-click it. What it does is in PowerShell, below, with comments.
rem   iDows-Setup.cmd /uninstall   removes it: "Uninstall iDows" in the Start menu, or Settings > Apps
setlocal
set "IDOWS_SETUP=%~f0"
set "IDOWS_SETUP_MODE=%~1"
cd /d "%SystemRoot%"
rem (all on one line: this file may be gone, or another, when PowerShell ends)
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "$t = [IO.File]::ReadAllText($env:IDOWS_SETUP, [Text.Encoding]::UTF8); & ([scriptblock]::Create($t.Substring($t.IndexOf('#PS' + '#'))))" & exit /b
#PS#
# Makes a Linux of its own in WSL, named iDows, installs iDows in it with its own scripts, and puts
# shortcuts on the desktop and in the Start menu. Run again it goes on where it stopped, and where
# iDows is installed already, also by hand in another Ubuntu, it only makes the shortcuts.
# With /shortcuts it only makes those anew (scripts/version.sh, after an update), with /uninstall it
# removes all of it.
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
$Mode = "$env:IDOWS_SETUP_MODE"
$Menu = Join-Path ([Environment]::GetFolderPath('Programs')) 'iDows'
$OnDesktop = Join-Path ([Environment]::GetFolderPath('Desktop')) 'iDows.lnk'
$Entry = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\iDows'  # in Settings > Apps
$RunOnce = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\RunOnce'

function Say($ko, $en) { Write-Host ''; Write-Host $(if ($Korean) { $ko } else { $en }) -ForegroundColor Cyan }
function Stop-Setup($ko, $en) {
    Write-Host ''; Write-Host $(if ($Korean) { $ko } else { $en }) -ForegroundColor Red
    Close-Setup 1
}
function Close-Setup($Result) {
    if (-not $Test -and $Mode -ne '/shortcuts') { cmd.exe /c pause }
    exit $Result
}
function Ask($ko, $en) { (Read-Host $(if ($Korean) { "$ko (y/n)" } else { "$en (y/n)" })) -eq 'y' }
trap { Write-Host $_ -ForegroundColor Red; Close-Setup 1 }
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

# The distribution that iDows is in: its own, or an Ubuntu where it was installed by hand
$Ready = 'cd ~/iDows 2>/dev/null && test -x scripts/boot.sh && test -f work/local/root/.system-volume'
function Find-Distro {
    $all = Read-Wsl @('--list', '--quiet')
    if ($all -contains $Name) { return $Name }
    foreach ($d in $all) {
        if ($d -notlike 'Ubuntu*') { continue }
        Read-Wsl @('-d', $d, '-e', 'sh', '-c', $Ready) | Out-Null
        if ($script:Code -eq 0) { return $d }
    }
}

if ($Mode -eq '/uninstall') {
    $Distro = Find-Distro
    if ($Distro -eq $Name) {
        Say 'iDows를 제거합니다. iOS와 macOS, 그 안에 설치한 앱과 데이터가 모두 지워지고 되돌릴 수 없습니다.' `
            'This removes iDows, with iOS, macOS and all apps and data in them. It cannot be undone.'
    } elseif ($Distro) {
        Say "iDows를 제거합니다. $Distro 의 ~/iDows 폴더가 iOS, macOS, 그 안의 앱과 데이터까지 모두 지워지고 되돌릴 수 없습니다. $Distro 의 다른 파일은 그대로 둡니다." `
            "This removes iDows: the folder ~/iDows in $Distro, with iOS, macOS and all apps and data in them. It cannot be undone. The rest of $Distro stays."
    } else {
        Say 'iDows의 바로가기와 설정을 제거합니다. (설치된 iDows는 찾지 못했습니다)' 'This removes the shortcuts and settings of iDows. (No installed iDows was found.)'
    }
    if (-not $Test -and -not (Ask '계속할까요?' 'Go on?')) { exit 0 }
    if ($Distro) {
        Say '제거하는 중입니다. 몇 분 걸릴 수 있습니다. 5분 넘게 그대로면 이 창을 닫고, PowerShell에서 wsl --shutdown 을 실행한 뒤 다시 제거해 주세요.' `
            'Removing it. This can take some minutes. After more than five, close this window, run wsl --shutdown in PowerShell, and remove it again.'
        if ($Distro -eq $Name) {
            # (nothing in it is kept, so nothing in it has to end in order)
            Invoke-Wsl @('--terminate', $Name)
            Invoke-Wsl @('--unregister', $Name)
        } else {
            Invoke-Wsl @('-d', $Distro, '-e', 'sh', '-c',
                'cd ~/iDows && { timeout -k 5 90 scripts/boot.sh stop; [ ! -d work/mac ] || timeout -k 5 90 scripts/mac.sh stop; }; cd && rm -rf ~/iDows')
        }
        if ($script:Code -ne 0) { Stop-Setup '제거하지 못했습니다. 위의 내용을 확인하고 다시 실행해 주세요.' 'It was not removed (above). Run this again.' }
    }
    Remove-Item -Force -ErrorAction SilentlyContinue $OnDesktop
    Remove-ItemProperty -ErrorAction SilentlyContinue -Path $RunOnce -Name 'iDowsSetup'
    foreach ($gone in $Menu, 'HKCU:\Software\iDows', $Entry, $Dir) {
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $gone
    }
    Say 'iDows를 제거했습니다. WSL은 다른 프로그램도 쓸 수 있어 그대로 두었습니다.' 'iDows is removed. WSL stays, as other programs may use it.'
    Close-Setup 0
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
    New-ItemProperty -Force -Path $RunOnce -Name 'iDowsSetup' `
        -Value "cmd.exe /c `"`"$Saved`"`"" | Out-Null
    Say 'Windows를 다시 시작해 주세요. 로그인하면 설치가 저절로 이어집니다.' `
        'Restart Windows. The installation goes on by itself once you sign in.'
    if (-not $Test -and (Ask '지금 다시 시작할까요? 열어 둔 파일은 먼저 저장하세요' 'Restart now? Save your files first')) {
        shutdown.exe /r /t 5
    }
    Close-Setup 0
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
$Distro = Find-Distro
$As = @()
if ($Distro -and $Distro -ne $Name) {
    Say "$Distro 에 설치된 iDows를 찾았습니다. 그것을 그대로 씁니다." "Found the iDows in $Distro, and uses that."
    Read-Wsl @('-d', $Distro, '-e', 'sh', '-c', 'test -x ~/iDows/scripts/launch.sh') | Out-Null
    if ($script:Code -ne 0) {
        Stop-Setup '설치된 iDows가 오래되었습니다. iDows 폴더에서 git pull 과 scripts/setup-gpu.sh 를 실행한 뒤 다시 실행해 주세요.' `
            'That iDows is old: run git pull and scripts/setup-gpu.sh in its folder, then this again.'
    }
} else {
    $As = @('-u', $User)
}
if ($Mode -eq '/shortcuts') {
    if (-not $Distro) { exit 1 }
} elseif (-not $Distro -or $Distro -eq $Name) {
    # Everything is asked here, so that the rest goes on by itself.
    $Mac = $false
    $Steps = 4
    $free = [math]::Floor((Get-PSDrive $env:LOCALAPPDATA.Substring(0, 1)).Free / 1GB)
    $needed = 110
    $has = ''
    if ($Distro) {
        $has = "$(Read-Wsl (@('-d', $Distro) + $As + @('-e', 'sh', '-c',
            'cd ~/iDows 2>/dev/null || exit 0; test -f work/local/root/private/var/.data-volume && echo ios; test -f work/mac/root/private/var/.data-volume && echo mac')))"
        if ($has -match 'ios') { $needed = 50 }
    }
    if (-not $Test -and $has -notmatch 'mac') {
        if ($free -ge $needed) {
            Say 'macOS도 설치할 수 있습니다(실험 기능). 14 GB를 더 내려받고 디스크를 30 GB 더 씁니다. Apple의 사용권은 macOS를 Apple 컴퓨터에서만 쓰도록 하므로, 써도 되는지는 직접 판단하셔야 합니다.' `
                'macOS can be installed too, as an experiment: 14 GB more to download, and 30 GB more of disk. Apple''s license allows macOS on computers of Apple''s make: whether you may use it here is yours to find out.'
            $Mac = Ask 'macOS도 설치할까요?' 'Install macOS too?'
            if ($Mac) { $Steps = 5 }
        } else {
            Say "macOS는 빼고 설치합니다. 함께 설치하려면 디스크 공간이 $needed GB 필요한데 $free GB 남아 있습니다. 나중에 iDows를 켤 때 설치할 수 있습니다." `
                "macOS is left out: with it, $needed GB of free disk are needed, and there are $free GB. iDows offers it again when you start it."
        }
    }
    if (-not $Distro) {
        if ($free -lt 60 -and -not $Test) {
            Stop-Setup "디스크 공간이 60 GB 필요한데 $free GB 남아 있습니다." "iDows needs 60 GB of free disk, and there are $free GB."
        }
        Say ('1/' + $Steps + '  iDows용 리눅스를 만듭니다. (이미 쓰는 우분투는 건드리지 않습니다)') ('1/' + $Steps + '  Making a Linux for iDows. (Others stay as they are.)')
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

    Say ('2/' + $Steps + '  iDows를 내려받습니다.') ('2/' + $Steps + '  Downloading iDows.')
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
        Say ('3/' + $Steps + '  빌드하고 Apple에서 iOS를 내려받습니다(11 GB). 오래 걸리니 이 창을 닫지 마세요.') `
            ('3/' + $Steps + '  Building, and downloading iOS from Apple (11 GB). This takes long: leave this window open.')
        Invoke-Wsl (@('-d', $Distro) + $As + @('-e', 'bash', '-lc', 'cd ~/iDows && scripts/setup.sh'))
        if ($script:Code -ne 0) { Stop-Setup '설치가 중간에 멈췄습니다. 다시 실행하면 이어서 합니다.' 'The installation stopped (above). Run this again to go on.' }
        Say ('4/' + $Steps + '  그래픽 가속을 준비합니다.') ('4/' + $Steps + '  Preparing the graphics.')
        Invoke-Wsl (@('-d', $Distro) + $As + @('-e', 'bash', '-lc', 'cd ~/iDows && scripts/setup-gpu.sh'))
        if ($script:Code -ne 0) { Stop-Setup '그래픽 가속을 준비하지 못했습니다. 다시 실행하면 이어서 합니다.' 'The graphics were not prepared (above). Run this again to go on.' }
        if ($Mac) {
            Say '5/5  Apple에서 macOS를 내려받아 설치합니다(14 GB).' '5/5  Downloading macOS from Apple (14 GB), and installing it.'
            Invoke-Wsl (@('-d', $Distro) + $As + @('-e', 'bash', '-lc', 'cd ~/iDows && scripts/mac.sh setup'))
            if ($script:Code -ne 0) {
                Say 'macOS는 설치하지 못했습니다(위의 내용). iOS는 쓸 수 있고, iDows를 켤 때 macOS를 다시 설치할 수 있습니다.' `
                    'macOS was not installed (above). iOS works without it, and iDows offers macOS again when you start it.'
            }
        }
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
New-Item -ItemType Directory -Force $Menu | Out-Null
# (one taken off the desktop stays off it)
if ($Mode -ne '/shortcuts' -or (Test-Path $OnDesktop)) { New-Shortcut (Split-Path $OnDesktop) 'iDows' $Wslg "$Where -- scripts/launch.sh" }
New-Shortcut $Menu 'iDows' $Wslg "$Where -- scripts/launch.sh"
New-Shortcut $Menu $(if ($Korean) { 'iDows 업데이트' } else { 'Update iDows' }) "$env:SystemRoot\System32\cmd.exe" `
    "/c wsl.exe $Where -e bash -lc scripts/update.sh & pause"
$Cmd = "$env:SystemRoot\System32\cmd.exe"
$Remove = "/c `"`"$Saved`" /uninstall`""
New-Shortcut $Menu $(if ($Korean) { 'iDows 제거' } else { 'Uninstall iDows' }) $Cmd $Remove
$Release = "$(Read-Wsl (@('-d', $Distro) + $As + @('-e', 'sh', '-c', 'cd ~/iDows && git describe --tags --always')) | Select-Object -Last 1)"
New-Item -Force $Entry | Out-Null
$Values = @{ DisplayName = 'iDows'; DisplayIcon = $Icon; DisplayVersion = $Release; Publisher = 'iDows'
    InstallLocation = $Dir; URLInfoAbout = $Repo; UninstallString = "$Cmd $Remove" }
foreach ($v in $Values.Keys) { New-ItemProperty -Force -Path $Entry -Name $v -Value $Values[$v] | Out-Null }
foreach ($v in 'NoModify', 'NoRepair') { New-ItemProperty -Force -Path $Entry -Name $v -Value 1 -PropertyType DWord | Out-Null }
if ($Mode -eq '/shortcuts') { exit 0 }

Say '설치가 끝났습니다. 바탕 화면이나 시작 메뉴의 iDows를 누르면 켜집니다. 처음 켤 때는 몇 분 걸립니다.' `
    'Done. iDows on the desktop or in the Start menu starts it. The first start takes some minutes.'
if (-not $Test -and (Ask '지금 켤까요?' 'Start it now?')) {
    Start-Process (Join-Path $Menu 'iDows.lnk')
}
Close-Setup 0
