# smfrec - record a standard MIDI file (PowerShell version)
# Equivalent to the POSIX smfrec shell script; requires midish.exe in PATH.
[CmdletBinding()]
param(
    [Parameter()] [switch]$a,
    [Parameter()] [switch]$m,
    [Parameter()] [switch]$x,
    [Parameter()] [switch]$y,
    [Parameter()] [string]$d = $env:MIDIDEV,
    [Parameter()] [string]$i = "",
    [Parameter()] [string]$g = "0",
    [Parameter(Position = 0, ValueFromRemainingArguments = $true)]
    [string[]]$Midifiles
)

if ($Midifiles.Count -ne 1 -or [string]::IsNullOrEmpty($Midifiles[0])) {
    Write-Error "usage: smfrec [-amxy] [-d device] [-i device] [-g measure] midifile"
    exit 2
}

$file = $Midifiles[0]
$device = if ($null -ne $d) { $d } else { "" }
$input = if ($null -ne $i) { $i } else { "" }
$pos = if ($null -ne $g) { $g } else { "0" }
$metronome = if ($m) { "on" } else { "off" }

$lines = @()
if ($a) {
    $lines += "if 1 {"
    $lines += ('    import "{0}"' -f $file)
    $lines += "}"
}
$lines += ('g {0}' -f $pos)
if ($device) {
    $lines += ('if "{0}" {{' -f $device)
    $lines += ('    dnew 0 "{0}" wo' -f $device)
    if ($x) { $lines += "    dclkrx 0" }
    if ($y) { $lines += "    dclktx {0}" }
    $lines += "}"
}
if ($input) {
    $lines += ('if "{0}" {{' -f $input)
    $lines += ('    dnew 1 "{0}" ro' -f $input)
    $lines += "    fnew myfilt"
    $lines += "    fmap {any {1 0..15}} {any {0 0..15}}"
    $lines += "}"
}
$lines += ('m {0}' -f $metronome)
$lines += "tnew rec"
$lines += "xnew sx"
$lines += "r"
$lines += ('export "{0}"' -f $file)

$tmpfile = Join-Path $env:TEMP ("midish_smfrec_{0}.msh" -f [System.IO.Path]::GetRandomFileName())
try {
    [System.IO.File]::WriteAllLines($tmpfile, $lines, [System.Text.UTF8Encoding]::new($false))
    $p = Start-Process -FilePath midish -ArgumentList '-b' `
        -RedirectStandardInput $tmpfile -NoNewWindow -Wait -PassThru
    exit $p.ExitCode
} finally {
    Remove-Item -LiteralPath $tmpfile -Force -ErrorAction SilentlyContinue
}
