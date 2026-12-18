# Resolve the framework selected by local CMake, or the locked submodule on a fresh checkout.
function Resolve-ABCFrameworkTool {
    param([Parameter(Mandatory)][string]$RelativePath, [string]$BuildDirectory = '.build/windows-vs2022')
    $abcProductRoot = Split-Path -Parent $PSScriptRoot
    $abcCandidates = [Collections.Generic.List[string]]::new()
    if ($env:ABC_SOURCE_DIR) { $abcCandidates.Add($env:ABC_SOURCE_DIR) }
    if ([string]::IsNullOrWhiteSpace($BuildDirectory)) { $BuildDirectory = '.build/windows-vs2022' }
    $abcBuildRoot = if ([IO.Path]::IsPathRooted($BuildDirectory)) { $BuildDirectory } else { Join-Path $abcProductRoot $BuildDirectory }
    $abcCachePath = Join-Path $abcBuildRoot 'CMakeCache.txt'
    if (Test-Path -LiteralPath $abcCachePath) {
        $abcCache = Get-Content -LiteralPath $abcCachePath -Raw
        $abcSource = [regex]::Match($abcCache, '(?m)^ABC_SOURCE_DIR:[^=]*=(.+)$')
        if ($abcSource.Success) { $abcCandidates.Add($abcSource.Groups[1].Value.Trim()) }
        if ($abcCache -match '(?m)^ABC_USE_SIBLING_CHECKOUT:BOOL=ON\r?$') {
            $abcCandidates.Add((Join-Path $abcProductRoot '../ABCFramework'))
        }
    }
    $abcCandidates.Add((Join-Path $abcProductRoot 'third_party/ABCFramework'))
    foreach ($abcCandidate in $abcCandidates) {
        $abcTool = Join-Path ([IO.Path]::GetFullPath($abcCandidate)) $RelativePath
        if (Test-Path -LiteralPath $abcTool -PathType Leaf) { return $abcTool }
    }
    throw "Shared tool missing: $RelativePath; initialize/update third_party/ABCFramework or set ABC_SOURCE_DIR"
}
