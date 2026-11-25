[CmdletBinding()]
param(
    [string]$IdfPath,
    [string]$BuildDir = 'build',
    [ValidateSet('build', 'reconfigure', 'size', 'version')]
    [string]$Action = 'build'
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$projectRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$savedEnvironment = @{}

function Set-BuildEnvironment([string]$Name, [string]$Value) {
    if (-not $savedEnvironment.ContainsKey($Name)) {
        $savedEnvironment[$Name] = [Environment]::GetEnvironmentVariable($Name, 'Process')
    }
    [Environment]::SetEnvironmentVariable($Name, $Value, 'Process')
}

function Get-InstalledIdf([string]$Candidate) {
    if ([string]::IsNullOrWhiteSpace($Candidate)) { return }
    $versionFile = Join-Path $Candidate 'tools/cmake/version.cmake'
    if (-not (Test-Path -LiteralPath (Join-Path $Candidate 'tools/idf.py'))) { return }
    if (-not (Test-Path -LiteralPath $versionFile)) { return }
    $content = Get-Content -LiteralPath $versionFile -Raw
    $parts = @()
    foreach ($field in @('MAJOR', 'MINOR', 'PATCH')) {
        if ($content -notmatch "set\(IDF_VERSION_$field\s+(\d+)\)") { return }
        $parts += $Matches[1]
    }
    [pscustomobject]@{
        Path = [IO.Path]::GetFullPath($Candidate)
        Version = [version]($parts -join '.')
    }
}

$exitCode = 1
try {
    if ($IdfPath) {
        $selectedIdf = Get-InstalledIdf $IdfPath
        if (-not $selectedIdf) { throw "Invalid ESP-IDF installation: $IdfPath" }
    } else {
        $candidates = @($env:IDF_PATH)
        $containers = @(
            (Join-Path $env:USERPROFILE '.espressif'),
            (Join-Path $env:USERPROFILE 'esp'),
            'C:/Espressif/frameworks',
            'C:/Espressif'
        )
        foreach ($container in $containers) {
            if (-not (Test-Path -LiteralPath $container)) { continue }
            $candidates += Join-Path $container 'esp-idf'
            foreach ($child in Get-ChildItem -LiteralPath $container -Directory) {
                $candidates += $child.FullName
                $candidates += Join-Path $child.FullName 'esp-idf'
            }
        }
        $installations = @($candidates | Select-Object -Unique | ForEach-Object { Get-InstalledIdf $_ })
        $selectedIdf = $installations | Sort-Object @{
            Expression = {
                if ($_.Version -eq [version]'5.5.2') { 0 }
                elseif ($_.Version.Major -eq 5 -and $_.Version.Minor -eq 5) { 1 }
                else { 2 }
            }
        }, @{ Expression = { $_.Version }; Descending = $true } | Select-Object -First 1
        if (-not $selectedIdf) { throw 'No existing ESP-IDF found. Pass -IdfPath; this script never installs a toolchain.' }
    }

    $toolRoots = @('C:/Espressif', $env:IDF_TOOLS_PATH, (Join-Path $env:USERPROFILE '.espressif'))
    if ($env:IDF_TOOLS_PATH) { $toolRoots += Split-Path $env:IDF_TOOLS_PATH -Parent }
    $toolsRoot = $toolRoots | Where-Object {
        $_ -and (Test-Path -LiteralPath (Join-Path $_ 'tools/xtensa-esp-elf'))
    } | Select-Object -First 1
    if (-not $toolsRoot) { throw 'Existing Xtensa tools not found; no tools will be downloaded.' }
    $toolsRoot = [IO.Path]::GetFullPath($toolsRoot)

    $pythonCandidates = @(
        (Join-Path $toolsRoot "tools/python/v$($selectedIdf.Version)/venv"),
        $env:IDF_PYTHON_ENV_PATH
    )
    foreach ($root in @($toolsRoot, (Join-Path $env:USERPROFILE '.espressif'))) {
        $venvRoot = Join-Path $root 'python_env'
        if (Test-Path -LiteralPath $venvRoot) {
            $pythonCandidates += @(Get-ChildItem -LiteralPath $venvRoot -Directory |
                Where-Object { $_.Name -like "idf$($selectedIdf.Version.Major).$($selectedIdf.Version.Minor)_*" } |
                ForEach-Object { $_.FullName })
        }
    }
    $pythonEnv = $pythonCandidates | Where-Object {
        $_ -and (Test-Path -LiteralPath (Join-Path $_ 'Scripts/python.exe'))
    } | Select-Object -First 1
    if (-not $pythonEnv) { throw 'Existing ESP-IDF Python environment not found; no environment will be created.' }
    $pythonEnv = [IO.Path]::GetFullPath($pythonEnv)
    $pythonExe = Join-Path $pythonEnv 'Scripts/python.exe'

    if (-not [IO.Path]::IsPathRooted($BuildDir)) { $BuildDir = Join-Path $projectRoot $BuildDir }
    $buildPath = [IO.Path]::GetFullPath($BuildDir)
    if (-not $buildPath.StartsWith($projectRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw '-BuildDir must be a directory inside this project.'
    }
    $logDir = Join-Path $projectRoot 'build_logs'
    New-Item -ItemType Directory -Path $logDir -Force | Out-Null
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $exportLog = Join-Path $logDir "environment-$stamp.log"
    $buildLog = Join-Path $logDir "$Action-$stamp.log"

    Set-BuildEnvironment 'IDF_PATH' $selectedIdf.Path
    # idf_tools.py itself appends /tools: C:/Espressif/tools would be one level too deep.
    Set-BuildEnvironment 'IDF_TOOLS_PATH' $toolsRoot
    Set-BuildEnvironment 'IDF_PYTHON_ENV_PATH' $pythonEnv
    Set-BuildEnvironment 'IDF_COMPONENT_MANAGER' '0'
    Set-BuildEnvironment 'PYTHONUTF8' '1'
    Set-BuildEnvironment 'PYTHONIOENCODING' 'utf-8'
    Set-BuildEnvironment 'PATH' ((Join-Path $pythonEnv 'Scripts') + ';' + $env:PATH)
    $previousPath = $env:PATH

    # Parse official exports as data; never execute a profile or Invoke-Expression.
    $ErrorActionPreference = 'Continue'
    $exports = @(& $pythonExe (Join-Path $selectedIdf.Path 'tools/idf_tools.py') export --format key-value 2>&1)
    $exportExitCode = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    $exports | ForEach-Object { $_.ToString() } | Set-Content -LiteralPath $exportLog -Encoding UTF8
    if ($exportExitCode -ne 0) { throw "ESP-IDF tool export failed; see $exportLog" }
    foreach ($line in $exports) {
        $entry = $line.ToString()
        if ($entry -match '^([A-Z][A-Z0-9_]*)=(.*)$') {
            $name = $Matches[1]
            $value = $Matches[2]
            if ($name -eq 'PATH') { $value = $value.Replace('%PATH%', $previousPath) }
            Set-BuildEnvironment $name $value
        } elseif ($entry -match '^(ERROR|WARNING):') {
            Write-Host $entry
        }
    }
    # Keep compiler cache writes inside the selected workspace build directory.
    Set-BuildEnvironment 'CCACHE_DIR' (Join-Path $buildPath '.ccache')
    foreach ($command in @('cmake.exe', 'ninja.exe', 'xtensa-esp32s3-elf-gcc.exe')) {
        if (-not (Get-Command $command -ErrorAction SilentlyContinue)) {
            throw "Required installed executable missing from exported PATH: $command"
        }
    }
    $constraintName = "espidf.constraints.v$($selectedIdf.Version.Major).$($selectedIdf.Version.Minor).txt"
    $standardConstraints = Join-Path $toolsRoot $constraintName
    $relocatedConstraints = Join-Path (Join-Path $toolsRoot 'tools') $constraintName
    if (-not (Test-Path -LiteralPath $standardConstraints)) {
        if (-not (Test-Path -LiteralPath $relocatedConstraints)) {
            throw "Existing Python constraint file missing: $constraintName. No file will be downloaded."
        }
        # EIM placed this file under tools/. Validate it directly rather than copying
        # anything into the global installation or weakening dependency validation.
        $ErrorActionPreference = 'Continue'
        $dependencyCheck = @(& $pythonExe (Join-Path $selectedIdf.Path 'tools/check_python_dependencies.py') `
            --requirements (Join-Path $selectedIdf.Path 'tools/requirements/requirements.core.txt') `
            --constraints $relocatedConstraints 2>&1)
        $dependencyExitCode = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        $dependencyCheck | ForEach-Object { $_.ToString() } | Add-Content -LiteralPath $exportLog -Encoding UTF8
        if ($dependencyExitCode -ne 0) { throw "Python dependencies failed validation; see $exportLog" }
        # idf.py repeats the requirement check; constraints were checked above at their actual location.
        Set-BuildEnvironment 'IDF_PYTHON_CHECK_CONSTRAINTS' '0'
    }
    Write-Host "ESP-IDF $($selectedIdf.Version): $($selectedIdf.Path)"
    Write-Host "Python: $pythonExe"
    Write-Host "Build directory: $buildPath"
    Write-Host "Log: $buildLog"
    $idfArguments = @('-C', $projectRoot, '-B', $buildPath)
    if ($Action -eq 'version') { $idfArguments = @('--version') }
    else { $idfArguments += $Action }
    $ErrorActionPreference = 'Continue'
    & $pythonExe (Join-Path $selectedIdf.Path 'tools/idf.py') @idfArguments 2>&1 |
        ForEach-Object { $_.ToString() } |
        Tee-Object -FilePath $buildLog
    $exitCode = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    if ($exitCode -ne 0) { Write-Host "ESP-IDF failed (exit $exitCode). See $buildLog" }
} catch {
    Write-Error $_ -ErrorAction Continue
    $exitCode = 1
} finally {
    foreach ($name in $savedEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name], 'Process')
    }
}
exit $exitCode
