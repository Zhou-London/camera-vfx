<#
.SYNOPSIS
  Manage the OXR OCR Docker container running inside WSL2.
.EXAMPLES
  .\tools\oxr.ps1                 # Start OXR and wait until http://127.0.0.1:8000/v1 is ready
  .\tools\oxr.ps1 start -NoWait   # Start OXR container and return immediately
  .\tools\oxr.ps1 status          # Check container and HTTP readiness
  .\tools\oxr.ps1 stop            # Stop OXR container and free GPU VRAM
  .\tools\oxr.ps1 logs            # Show recent container logs
#>
param(
    [Parameter(Position = 0)]
    [ValidateSet('start', 'stop', 'restart', 'status', 'logs')]
    [string]$Action = 'start',

    [string]$Distro = '',
    [string]$Container = 'oxr',
    [string]$Url = 'http://127.0.0.1:8000/docs',
    [int]$TimeoutSec = 300,
    [switch]$NoWait
)

$ErrorActionPreference = 'Stop'

function Invoke-WslDocker([string[]]$DockerArgs) {
    $wslArgs = @()
    if ($Distro) { $wslArgs += @('-d', $Distro) }
    $wslArgs += @('--', 'docker') + $DockerArgs
    & wsl.exe @wslArgs
}

function Test-OxrHttp([int]$TimeoutMs = 1500) {
    try {
        $req = [System.Net.HttpWebRequest]::Create($Url)
        $req.Method = 'GET'
        $req.Timeout = $TimeoutMs
        $req.ReadWriteTimeout = $TimeoutMs
        $resp = $req.GetResponse()
        $code = [int]$resp.StatusCode
        $resp.Close()
        return ($code -ge 200 -and $code -lt 300)
    } catch {
        return $false
    }
}

function Wait-DockerReady {
    for ($i = 0; $i -lt 30; $i++) {
        Invoke-WslDocker @('info') 2>$null | Out-Null
        if ($LASTEXITCODE -eq 0) { return }
        Start-Sleep -Seconds 1
    }
    throw "Docker daemon in WSL did not become ready. Check WSL systemd/docker service."
}

function Get-ContainerState {
    $out = Invoke-WslDocker @('inspect', '-f', '{{.State.Status}}', $Container) 2>$null
    if ($LASTEXITCODE -ne 0) { return 'missing' }
    return ($out | Out-String).Trim()
}

function Wait-OxrReady {
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $nextInspectSec = 10
    Write-Host "Waiting for OXR model to load (typically 1-2 minutes)..."
    while ($sw.Elapsed.TotalSeconds -lt $TimeoutSec) {
        if (Test-OxrHttp 2000) {
            Write-Host ("`rOXR is ready at http://127.0.0.1:8000/v1 ({0:F1}s)       " -f $sw.Elapsed.TotalSeconds) -ForegroundColor Green
            return
        }
        if ($sw.Elapsed.TotalSeconds -ge $nextInspectSec) {
            $nextInspectSec += 10
            $st = Get-ContainerState
            if ($st -ne 'running') {
                Write-Host ""
                Write-Error "Container '$Container' is not running (state: $st). Recent logs:"
                Invoke-WslDocker @('logs', '--tail', '30', $Container)
                exit 1
            }
        }
        Write-Host -NoNewline ("`rWaiting for OXR... {0}s   " -f [int]$sw.Elapsed.TotalSeconds)
        Start-Sleep -Seconds 2
    }
    Write-Host ""
    Write-Error "Timed out waiting for OXR after ${TimeoutSec}s. Check logs with: .\tools\oxr.ps1 logs"
    exit 1
}

switch ($Action) {
    'status' {
        if (Test-OxrHttp 1500) {
            Write-Host "OXR HTTP: READY (http://127.0.0.1:8000/v1)" -ForegroundColor Green
            exit 0
        }
        Write-Host "OXR HTTP: unreachable ($Url)" -ForegroundColor Yellow
        $st = Get-ContainerState
        Write-Host "WSL Docker container '$Container': $st"
        exit 1
    }

    'logs' {
        Invoke-WslDocker @('logs', '--tail', '60', $Container)
        exit $LASTEXITCODE
    }

    'stop' {
        Wait-DockerReady
        $st = Get-ContainerState
        if ($st -eq 'missing') {
            Write-Host "Container '$Container' does not exist." -ForegroundColor Yellow
            exit 0
        }
        if ($st -ne 'running') {
            Write-Host "Container '$Container' is already stopped (state: $st)."
            exit 0
        }
        Write-Host "Stopping OXR container '$Container'..."
        Invoke-WslDocker @('stop', $Container) | Out-Null
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "OXR stopped (GPU VRAM released)." -ForegroundColor Green
        exit 0
    }

    'restart' {
        Wait-DockerReady
        $st = Get-ContainerState
        if ($st -eq 'missing') {
            Write-Error "Container '$Container' not found. Deploy it first with tools/deploy_oxr_wsl.sh."
            exit 1
        }
        Write-Host "Restarting OXR container '$Container'..."
        Invoke-WslDocker @('restart', $Container) | Out-Null
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        if ($NoWait) {
            Write-Host "OXR container restarting in background." -ForegroundColor Cyan
            exit 0
        }
        Wait-OxrReady
        exit 0
    }

    'start' {
        if (Test-OxrHttp 1500) {
            Write-Host "OXR is already ready at http://127.0.0.1:8000/v1" -ForegroundColor Green
            exit 0
        }
        Write-Host "Waking WSL and starting Docker container '$Container'..."
        Wait-DockerReady
        $st = Get-ContainerState
        if ($st -eq 'missing') {
            Write-Error "Container '$Container' not found. Deploy it first with tools/deploy_oxr_wsl.sh."
            exit 1
        }
        if ($st -ne 'running') {
            Invoke-WslDocker @('start', $Container) | Out-Null
            if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        }
        if ($NoWait) {
            Write-Host "OXR container started in background (CameraVFX will auto-connect once loaded)." -ForegroundColor Cyan
            exit 0
        }
        Wait-OxrReady
        exit 0
    }
}
