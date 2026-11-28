param(
    [Parameter(Mandatory=$true)][string]$MarkerPath,
    [Parameter(Mandatory=$true)][string]$ResultPath
)

$peakCl = 0
$peakC1xx = 0
$peakCombined = 0

while (Test-Path -LiteralPath $MarkerPath) {
    $cl = @(Get-Process -Name cl -ErrorAction SilentlyContinue).Count
    $c1xx = @(Get-Process -Name c1xx -ErrorAction SilentlyContinue).Count
    $combined = $cl + $c1xx
    if ($cl -gt $peakCl) { $peakCl = $cl }
    if ($c1xx -gt $peakC1xx) { $peakC1xx = $c1xx }
    if ($combined -gt $peakCombined) { $peakCombined = $combined }
    Start-Sleep -Milliseconds 100
}

"PEAK_CL=$peakCl`r`nPEAK_C1XX=$peakC1xx`r`nPEAK_COMBINED=$peakCombined" |
    Set-Content -LiteralPath $ResultPath -Encoding ASCII
