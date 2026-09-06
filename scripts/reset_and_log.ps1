param(
    [string]$Port = 'COM26',
    [string]$PyExe = 'C:\Espressif\tools\python\v6.0.2\venv\Scripts\python.exe',
    [int]$ListenMs = 10000,
    [string]$Filter = ''
)
# 1) 复位设备（esptool 复位并释放串口）
& $PyExe -m esptool --chip esp32s3 -p $Port --before default-reset --after hard-reset read_flash 0 16 "$env:TEMP\_rst.bin" 2>&1 | Out-Null
Remove-Item "$env:TEMP\_rst.bin" -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

# 2) 立即打开串口抓启动日志
Add-Type -AssemblyName System.IO.Ports
$p = [System.IO.Ports.SerialPort]::new()
$p.PortName = $Port
$p.BaudRate = 115200
$p.Parity = [System.IO.Ports.Parity]::None
$p.DataBits = 8
$p.StopBits = [System.IO.Ports.StopBits]::One
$p.ReadTimeout = 1000
try { $p.Open() } catch { Write-Output "OPEN_FAIL: $_"; exit 1 }
$deadline = [DateTime]::Now.AddMilliseconds($ListenMs)
while ([DateTime]::Now -lt $deadline) {
    try { $line = $p.ReadLine() } catch { continue }
    if ($Filter -eq '' -or $line -match $Filter) {
        Write-Output $line
    }
}
$p.Close()
Write-Output '---DONE---'
