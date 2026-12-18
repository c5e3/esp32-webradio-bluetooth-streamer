# Speaks each line of a job file into a WAV file using a Windows voice.
# Job file: UTF-8, one "text<TAB>output.wav" per line.
# The voice is chosen by a substring of its name or language tag (e.g.
# "Zira", "de-AT"). OneCore voices (Settings > Time & Language > Speech) are
# tried first, then classic SAPI desktop voices.
# Called by make_voice_clips.py; Windows PowerShell 5.1.
param(
    [Parameter(Mandatory = $true)][string]$Voice,
    [Parameter(Mandatory = $true)][string]$JobFile
)
$ErrorActionPreference = 'Stop'

$jobs = Get-Content -LiteralPath $JobFile -Encoding UTF8 | Where-Object { $_ -match "`t" } | ForEach-Object {
    $p = $_ -split "`t", 2
    [pscustomobject]@{ Text = $p[0]; Path = $p[1] }
}

# --- OneCore voices (WinRT) --------------------------------------------------
$null = [Windows.Media.SpeechSynthesis.SpeechSynthesizer, Windows.Media.SpeechSynthesis, ContentType = WindowsRuntime]
$null = [Windows.Storage.Streams.DataReader, Windows.Storage.Streams, ContentType = WindowsRuntime]
Add-Type -AssemblyName System.Runtime.WindowsRuntime
$asTask = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and
    $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' } | Select-Object -First 1
function Wait-Op($op, [type]$resultType) {
    $task = $asTask.MakeGenericMethod($resultType).Invoke($null, @($op))
    $task.Wait() | Out-Null
    $task.Result
}

$oneCore = [Windows.Media.SpeechSynthesis.SpeechSynthesizer]::AllVoices | Where-Object {
    $_.DisplayName -like "*$Voice*" -or $_.Language -like "*$Voice*" -or $_.Id -like "*$Voice*" } | Select-Object -First 1

if ($oneCore) {
    Write-Host "Voice: $($oneCore.DisplayName) ($($oneCore.Language), OneCore)"
    $synth = New-Object Windows.Media.SpeechSynthesis.SpeechSynthesizer
    $synth.Voice = $oneCore
    foreach ($j in $jobs) {
        $stream = Wait-Op ($synth.SynthesizeTextToStreamAsync($j.Text)) ([Windows.Media.SpeechSynthesis.SpeechSynthesisStream])
        $size = [uint32]$stream.Size
        $reader = New-Object Windows.Storage.Streams.DataReader($stream.GetInputStreamAt(0))
        $null = Wait-Op ($reader.LoadAsync($size)) ([uint32])
        $bytes = New-Object byte[] $size
        $reader.ReadBytes($bytes)
        [IO.File]::WriteAllBytes($j.Path, $bytes)   # already a complete WAV file
        $reader.Dispose(); $stream.Dispose()
    }
    exit 0
}

# --- Classic desktop voices (SAPI) -------------------------------------------
Add-Type -AssemblyName System.Speech
$desk = New-Object System.Speech.Synthesis.SpeechSynthesizer
$info = $desk.GetInstalledVoices() | Where-Object {
    $_.Enabled -and ($_.VoiceInfo.Name -like "*$Voice*" -or $_.VoiceInfo.Culture.Name -like "*$Voice*") } | Select-Object -First 1
if (-not $info) {
    Write-Error "No installed voice matches '$Voice'."
    exit 1
}
Write-Host "Voice: $($info.VoiceInfo.Name) ($($info.VoiceInfo.Culture), desktop)"
$desk.SelectVoice($info.VoiceInfo.Name)
foreach ($j in $jobs) {
    $desk.SetOutputToWaveFile($j.Path)
    $desk.Speak($j.Text)
}
$desk.SetOutputToNull()
exit 0
