# Installs the virtual MIDI port with the real exe and uses it through Windows.
# Changes HKLM: meant for a disposable machine such as a GitHub runner.
$ErrorActionPreference = 'Stop'
$app = "$PWD/build64/Release/LeapMIDI.exe"
$views = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Drivers32', 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows NT\CurrentVersion\Drivers32'

function Run($exe, $list, [switch]$Fails) {
    $p = Start-Process $exe $list -NoNewWindow -PassThru -Wait
    if ([bool]$p.ExitCode -ne [bool]$Fails) { throw "$exe $list returned $($p.ExitCode)" }
}
function Slots($key) { (0..9 | ForEach-Object { $n = if ($_) { "midi$_" } else { 'midi' }; "$n=" + (Get-ItemProperty $key).$n }) -join ' ' }
function Fill($values) {  # midi1..midi9, both views
    foreach ($v in $views) { 1..9 | ForEach-Object {
        if ($values[$_ - 1]) { Set-ItemProperty $v "midi$_" $values[$_ - 1] } else { Remove-ItemProperty $v "midi$_" -ErrorAction Ignore }
    } }
}
function Ours($key) { @(1..9 | Where-Object { (Get-ItemProperty $key)."midi$_" -eq 'leapmidi.dll' }) }
function Listen { foreach ($b in 'build64', 'build32') { Run "$b/Release/midi_listen.exe" '--selftest' } }
$install = '--install-driver', '--quiet'
$uninstall = '--uninstall-driver', '--quiet'

# name, midi1..midi9 before, the slot we expect to get (0 = must refuse)
$w = 'wdmaud.drv'
$cases = @(
    @('empty list',                    @($null, $null, $null, $null, $null, $null, $null, $null, $null), 1),
    @('full of wdmaud.drv repeats',    @($w, $w, $w, $w, $w, $w, $w, $w, $w), 9),
    @('repeats among other drivers',   @('wdmaud2.drv', $w, 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll'), 2),
    @('one left by a removed program', @('midimap.dll', 'midimap.dll', 'gone-synth.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll'), 3),
    @('all in real use',               @('midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll', 'midimap.dll'), 0)
)
foreach ($c in $cases) {
    "== $($c[0])"
    Fill $c[1]
    $before = $views | ForEach-Object { Slots $_ }
    if ($c[2]) { Run $app $install; Run $app $install } else { Run $app $install -Fails }  # twice: must not register twice
    foreach ($v in $views) { $got = Ours $v; if ("$got" -ne $(if ($c[2]) { "$($c[2])" } else { '' })) { throw "expected slot $($c[2]), got '$got': $(Slots $v)" } }
    if ($c[2] -in 1, 9) { Listen }
    Run $app $uninstall
    $after = $views | ForEach-Object { Slots $_ }
    if (Compare-Object $before $after -SyncWindow 0) { throw "not restored:`n$before`n$after" }
    if (Test-Path HKLM:\SOFTWARE\LeapMIDI) { throw 'our key was left behind' }
}
if (Test-Path C:\Windows\System32\leapmidi.dll) { throw 'the DLL was left behind' }

"== Windows rebuilds the list"
Fill (@($w) * 9)
Run $app $install
Restart-Service AudioEndpointBuilder -Force -ErrorAction Continue
Start-Sleep 3
"after restarting AudioEndpointBuilder: $(Slots $views[0])"
Fill (@($w) * 9)   # what the rebuild does on affected versions
Run $app $install  # the Repair port button
Listen

"== the whole app: simulated infrared pictures in, notes out, two programs listening"
$demo = Start-Process $app '--demo', '--mode', '0', '--seconds', '14' -PassThru
Start-Sleep 3
$a = Start-Process build64/Release/midi_listen.exe '--expect', '8' -NoNewWindow -PassThru; $null = $a.Handle
$b = Start-Process build32/Release/midi_listen.exe '--expect', '8' -NoNewWindow -PassThru; $null = $b.Handle
$a.WaitForExit(); $b.WaitForExit()
if ($a.ExitCode -or $b.ExitCode) { throw 'the demo was not received' }
if (-not $demo.WaitForExit(15000)) { $demo.Kill(); throw 'the app did not close' }
Run $app $uninstall
'port test passed'
