param(
    [Parameter(Mandatory = $true)]
    [ValidateSet("tools", "docs", "remove")]
    [string]$Action,
    [string]$BinDir,
    [string]$LibDir,
    [string]$ManDir,
    [string]$DocDir
)

$ErrorActionPreference = "Stop"
$executables = @("sub.exe", "subc.exe", "subi.exe")
$manPages = @("sub.1", "subc.1", "subi.1", "subpkg.1")

switch ($Action) {
    "tools" {
        if (-not (Test-Path -LiteralPath "subpkg/subpkg.sb" -PathType Leaf)) {
            throw "The subpkg sources are missing. Run git submodule update --init subpkg before installing."
        }
        $stdlibDir = Join-Path $LibDir "stdlib"
        $subpkgDir = Join-Path $LibDir "subpkg"
        $subpkgSrcDir = Join-Path $subpkgDir "src"
        New-Item -ItemType Directory -Force -Path $BinDir, $stdlibDir, $subpkgSrcDir | Out-Null
        Copy-Item -LiteralPath $executables -Destination $BinDir -Force
        Copy-Item -LiteralPath "$PSScriptRoot/subpkg.cmd" -Destination $BinDir -Force
        Copy-Item -Path "stdlib/*.sb" -Destination $stdlibDir -Force
        Copy-Item -LiteralPath "subpkg/subpkg.sb" -Destination $subpkgDir -Force
        Copy-Item -Path "subpkg/src/*.sb" -Destination $subpkgSrcDir -Force
    }
    "docs" {
        New-Item -ItemType Directory -Force -Path $ManDir, $DocDir | Out-Null
        $manSources = $manPages | ForEach-Object { Join-Path "installer/man" $_ }
        Copy-Item -LiteralPath $manSources -Destination $ManDir -Force
        Copy-Item -LiteralPath "README.md", "LICENSE" -Destination $DocDir -Force
    }
    "remove" {
        $installed = @($LibDir, $DocDir)
        $installed += ($executables + "subpkg.cmd") | ForEach-Object { Join-Path $BinDir $_ }
        $installed += $manPages | ForEach-Object { Join-Path $ManDir $_ }
        foreach ($path in $installed) {
            if (Test-Path -LiteralPath $path) {
                Remove-Item -LiteralPath $path -Recurse -Force
            }
        }
    }
}
