[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateNotNullOrEmpty()]
    [string[]]$EngineRoot,

    [ValidateNotNullOrEmpty()]
    [string]$OutputRoot = (Join-Path $PSScriptRoot '..\..\CryToolsPackages')
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$sourceDir = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$sourceDescriptor = Join-Path $sourceDir 'CryTools.uplugin'
$packageRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputRoot)
$sourcePrefix = $sourceDir.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar

# Check the full matrix before invoking AutomationTool, which clears its package directory.
$builds = @(
    foreach ($root in $EngineRoot) {
        $engineDir = (Resolve-Path -LiteralPath $root).Path
        $versionPath = Join-Path $engineDir 'Engine\Build\Build.version'
        $runUat = Join-Path $engineDir 'Engine\Build\BatchFiles\RunUAT.bat'
        $editor = Join-Path $engineDir 'Engine\Binaries\Win64\UnrealEditor.exe'
        if (!(Test-Path -LiteralPath $versionPath -PathType Leaf) -or
            !(Test-Path -LiteralPath $runUat -PathType Leaf) -or
            !(Test-Path -LiteralPath $editor -PathType Leaf)) {
            throw "An Unreal Engine Win64 editor installation is required at '$engineDir'."
        }

        $version = Get-Content -LiteralPath $versionPath -Raw | ConvertFrom-Json
        if ($version.MajorVersion -ne 5 -or $version.MinorVersion -notin (5..9)) {
            throw "Engine '$engineDir' is outside the CryTools target range of UE 5.5 through 5.9."
        }

        $minor = "5.$($version.MinorVersion)"
        $package = Join-Path $packageRoot "UE_${minor}.$($version.PatchVersion)\CryTools"
        if ($package.StartsWith($sourcePrefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Choose a package folder outside the CryTools source directory."
        }
        if (Test-Path -LiteralPath $package) {
            throw "Package output already exists at '$package'. Choose an unused output folder."
        }

        [pscustomobject]@{ RunUat = $runUat; Package = $package; Minor = $minor }
    }
)

if (@($builds.Package | Sort-Object -Unique).Count -ne $builds.Count) {
    throw 'Multiple engine paths resolve to the same versioned package directory.'
}

foreach ($build in $builds) {
    Write-Host "Building CryTools for UE $($build.Minor) (Win64)"
    & $build.RunUat BuildPlugin "-Plugin=$sourceDescriptor" "-Package=$($build.Package)" '-TargetPlatforms=Win64'
    if ($LASTEXITCODE -ne 0) {
        throw "BuildPlugin failed for UE $($build.Minor) with exit code $LASTEXITCODE."
    }

    $descriptorPath = Join-Path $build.Package 'CryTools.uplugin'
    $modulePath = Join-Path $build.Package 'Binaries\Win64\UnrealEditor-CryImporter.dll'
    $descriptor = Get-Content -LiteralPath $descriptorPath -Raw | ConvertFrom-Json
    if ($descriptor.EngineVersion -ne "$($build.Minor).0" -or !$descriptor.Installed -or
        !(Test-Path -LiteralPath $modulePath -PathType Leaf)) {
        throw "Unexpected engine metadata or missing Win64 editor binary in '$($build.Package)'."
    }

    Write-Host "Package ready at $($build.Package)"
}
