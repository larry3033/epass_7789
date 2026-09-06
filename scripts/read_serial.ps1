param(
    [string]$Port = 'COM26',
    [int]$Baud = 115200,
    [int]$TimeoutMs = 8000,
    [string]$Filter = ''
)
$p = New-Object System.IO.Ports.SerialPort($Port, $Baud, [System.IO.Ports.Parity]::None, 8, [System.IO.Ports.StopBits]::One)
$p.ReadTimeout = 1000
try { $p.Open() } catch { Write-Output "OPEN_FAIL: $_"; exit 1 }
Start-Sleep -Milliseconds 300
$deadline = [DateTime]::Now.AddMilliseconds($TimeoutMs)
while ([DateTime]::Now -lt $deadline) {
    try { $line = $p.ReadLine() } catch { continue }
    if ($Filter -eq '' -or $line -match $Filter) {
        Write-Output $line
    }
}
$p.Close()
Write-Output '---DONE---'
