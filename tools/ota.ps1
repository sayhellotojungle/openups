param(
    [string]$Ip = "192.168.1.100",
    [string]$User = "admin",
    [Parameter(Mandatory)][string]$Pass,
    [string]$Image = "release/openups-2.0.0-ota.bin"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$file = Join-Path $root ($Image -replace '/', [IO.Path]::DirectorySeparatorChar)
if (-not (Test-Path -LiteralPath $file)) {
    throw "image not found: $file"
}
$full = (Resolve-Path -LiteralPath $file).Path
$size = (Get-Item -LiteralPath $full).Length
$sha = (Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash.ToLower()
Write-Output "image=$full size=$size sha256=$sha"

$base = "http://${Ip}"
$before = curl.exe -s -m 8 -u "${User}:${Pass}" "$base/api/status"
Write-Output "before=$before"

$form = "firmware=@$full;type=application/octet-stream"
$upload = curl.exe -s -m 300 -u "${User}:${Pass}" -F $form --write-out ' HTTP:%{http_code}' "$base/firmware"
Write-Output "upload=$upload"

Start-Sleep -Seconds 15
$status = ""
for ($i = 0; $i -lt 40; $i++) {
    $status = curl.exe -s -m 5 -u "${User}:${Pass}" "$base/api/status"
    if ($status) { break }
    Start-Sleep -Seconds 3
}
Write-Output "after=$status"

$boot = curl.exe -s -m 10 -u "${User}:${Pass}" "$base/api/bootstrap"
Write-Output "bootstrap=$boot"

$diag = curl.exe -s -m 10 -u "${User}:${Pass}" "$base/api/diag"
Write-Output "diag=$diag"
