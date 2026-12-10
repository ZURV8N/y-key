param(
    [string]$Port = ""
)

# Auto-detect Espressif USB Serial port (VID 303A) if not specified
if (-not $Port) {
    $dev = Get-PnpDevice -Class Ports -Status OK -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -match 'VID_303A' } |
        Select-Object -First 1

    if ($dev -and $dev.FriendlyName -match '\((COM\d+)\)') {
        $Port = $Matches[1]
    } else {
        Write-Error "Could not auto-detect Y-Board COM port. Pass -Port COMx manually."
        exit 1
    }
}

$epoch = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
Write-Host "Syncing Y-Board on $Port with UTC Unix timestamp $epoch..."

$serial = New-Object System.IO.Ports.SerialPort $Port, 115200, None, 8, One
$serial.DtrEnable = $true
$serial.RtsEnable = $true
$serial.ReadTimeout = 2000
$serial.NewLine = "`n"

try {
    $serial.Open()
    Start-Sleep -Milliseconds 150
    $serial.DiscardInBuffer()
    $serial.WriteLine("T$epoch")

    # Read response line(s) briefly
    $deadline = (Get-Date).AddSeconds(2)
    while ((Get-Date) -lt $deadline) {
        try {
            $line = $serial.ReadLine().Trim()
            if ($line) {
                Write-Host "Y-Board: $line"
                if ($line -like "TIME_OK*") {
                    break
                }
            }
        } catch [System.TimeoutException] {
            break
        }
    }
} finally {
    if ($serial.IsOpen) {
        $serial.Close()
    }
}
