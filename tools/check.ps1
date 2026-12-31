param(
    [string]$Ip = "192.168.1.100",
    [string]$User = "admin",
    [Parameter(Mandatory)][string]$Pass
)

$base = "http://${Ip}"
foreach ($path in @('/api/status', '/api/bms', '/api/power', '/api/diag', '/api/calibration', '/api/raw-files', '/api/log-files')) {
    $body = curl.exe -s -m 10 -u "${User}:${Pass}" "$base$path"
    Write-Output "$path => $body"
}
