# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$listName = 'msbuild/platform-remaining.json'

$sharedFolders = 'src/Common', 'src/Engine', 'src/OutputBridge', 'src/Server', 'src/Tools'
$windowsOnlyFiles = '^src/Common/platform/(.+/)?(win|mac)/|^src/OutputBridge/mac/|^src/Engine/decode/win/|' +
    '^src/OutputBridge/((AsioCallbacks|AsioOutput|KsOutput|WasapiOutput)\.(cpp|h)|DeviceWatcher\.cpp|' +
    '(AsioAbi|Mmcss|WaveFormat|GuidText|CallbackTiming)\.h)$'

$windowsHeaders = '^(wil|winrt|wrl)/|' +
    '^(win\w+|ws2\w+|mswsock|wtypes\w*|shl\w+|shell\w+|shobj\w+|shldisp|knownfolders|objbase|objidl|oaidl|ole\w+|unknwn|' +
    'prop(sys|idl|key|keydef|varutil)|\w+api|\w+apiset|[bn]crypt|sddl|dbghelp|processsnapshot|tlhelp32|avrt|mm(system|reg)|' +
    'audio(client|policy)|functiondiscoverykeys\w*|ks|ksmedia|ksproxy|cfgmgr32|devpkey|initguid|netfw|netlistmgr|' +
    'lm(access|apibuf|cons|erref|share|wksta)?|xmllite|msxml\w*|powrprof|exdisp|strsafe|tchar|atl\w+|comdef|comutil|' +
    'conio|share|process|io|direct)\.h$'
$windowsIncludeOfOurs = '(^|/)win/'

$verbs = 'Add|Adjust|Allocate|Allow|Assign|Attach|Av|BCrypt|Begin|Call|Cancel|Char|Clear|Close|Co|Compare|Connect|Convert|Copy|' +
    'Create|Crypt|Delete|Device|Disable|Disconnect|Duplicate|Enable|End|Enter|Enum|Exit|Expand|FileTime|Find|Flush|Format|Free|' +
    'Generate|Get|Global|Heap|Initialize|Interlocked|Is|LCMap|Leave|Load|Local|Lock|Map|Message|MiniDump|Move|MultiByte|NCrypt|' +
    'Net|Normalize|Nt|Open|Output|Path|Peek|Post|Power|Pss|Query|Queue|Raise|Read|Reg|Register|Release|Remove|Replace|Reset|' +
    'Resolve|Resume|Ro|Rtl|SH|Secure|Send|Set|Shell|Show|Signal|Sleep|Str|Suspend|Switch|System|Terminate|Tls|Try|Unlock|Unmap|' +
    'Unregister|Update|Verify|Virtual|WNet|WSA|Wait|Wide|WinHttp|Write'
$windowsCalls = [regex] "(?<![\w.>])((?:$verbs)[A-Z]\w*|Sleep|_w[a-z]\w*|_(?:kbhit|getch|getpid|fsopen|beginthreadex)|(?:close|ioctl)socket)\s*\("
$windowsTypes = [regex] ('\b(HANDLE|HMODULE|HWND|HRESULT|HKEY|SOCKET|INVALID_SOCKET|DWORD|LPVOID|LP?C?WSTR|LARGE_INTEGER|' +
    'ULARGE_INTEGER|FILETIME|SYSTEMTIME|OVERLAPPED|SECURITY_ATTRIBUTES|MAX_PATH|__try|__except)\b')
$commentsAndTexts = [regex] ('(?s)R"(?<tag>[^\s()\\]{0,16})\(.*?\)\k<tag>"|//[^\r\n]*|/\*.*?\*/|"(?:\\.|[^"\\\r\n])*"|' +
    "(?<![0-9a-fA-F])'(?:\\.|[^'\\\r\n])+'")
$includes = [regex] '(?m)^[ \t]*#[ \t]*include[ \t]*[<"](?<name>[^>"]+)[>"]'
$ownTypes = [regex] '\b(?:class|struct|enum|using)\s+(\w+)'

$files = @(git -C $root ls-files --cached --others --exclude-standard -- $sharedFolders |
    Where-Object { $_ -match '\.(cpp|h)$' -and $_ -notmatch $windowsOnlyFiles -and (Test-Path -LiteralPath (Join-Path $root $_)) } |
    Sort-Object -Unique)
if ($LASTEXITCODE) { throw 'git ls-files failed' }
if (-not $files) { throw 'no shared source files found' }

$includesOf = @{}
$codeOf = @{}
$declared = [System.Collections.Generic.HashSet[string]]::new()
foreach ($file in $files) {
    $text = [System.IO.File]::ReadAllText((Join-Path $root $file))
    $includesOf[$file] = @($includes.Matches($text) | ForEach-Object { $_.Groups['name'].Value })
    $codeOf[$file] = $commentsAndTexts.Replace($text, ' ')
    foreach ($type in $ownTypes.Matches($codeOf[$file])) { [void] $declared.Add($type.Groups[1].Value) }
}

$uses = @{}
foreach ($file in $files) {
    $found = @($includesOf[$file] | Where-Object { $_ -match $windowsHeaders -or $_ -match $windowsIncludeOfOurs } |
        ForEach-Object { "includes $_" })
    $found += @($windowsCalls.Matches($codeOf[$file]) | ForEach-Object { $_.Groups[1].Value } |
        Where-Object { -not $declared.Contains($_) } | ForEach-Object { "calls $_" })
    $found += @($windowsTypes.Matches($codeOf[$file]) | ForEach-Object { "uses $($_.Value)" })
    if ($found) { $uses[$file] = @($found | Select-Object -Unique) }
}

$remaining = @{}
$list = Get-Content -Raw -Encoding utf8 (Join-Path $root $listName) | ConvertFrom-Json
foreach ($entry in $list.PSObject.Properties) { $remaining[$entry.Name] = $entry.Value }

$problems = @(
    foreach ($file in $files | Where-Object { $uses.ContainsKey($_) -and -not $remaining.ContainsKey($_) }) {
        "$file belongs to shared code but $($uses[$file] -join ', '): call a header of src/Common/platform instead"
    }
    foreach ($file in $remaining.Keys | Sort-Object) {
        if ($files -cnotcontains $file) { "$listName lists $file, which is no shared source file" }
        elseif (-not $uses.ContainsKey($file)) { "$listName still lists $file, which no longer needs Windows: remove its entry" }
        elseif ([string]::IsNullOrWhiteSpace($remaining[$file])) { "$listName gives no reason for $file" }
    }
)
if ($problems) { throw "Platform check failed:`n$($problems -join "`n")" }
Write-Host "Platform check passed: $($files.Count) shared files, $($remaining.Count) still waiting for a platform header"
