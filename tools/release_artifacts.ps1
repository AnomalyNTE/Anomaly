# Product dependency inventory; archive and SPDX algorithms live in the shared framework.
function Get-AnomalySbomDependencies([string]$Component) {
    $all = @(
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-abcframework'; Name = 'ABCFramework'; Version = '1.1.1'
            License = 'AGPL-3.0-only'; Source = 'https://github.com/DetourWorks/ABCFramework'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-imgui'; Name = 'Dear ImGui'; Version = '1.91.9b'
            License = 'MIT'; Source = 'https://github.com/ocornut/imgui/tree/v1.91.9b'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-minhook'; Name = 'MinHook'; Version = '1.3.4'
            License = 'BSD-2-Clause'; Source = 'https://github.com/TsudaKageyu/minhook/tree/v1.3.4'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-nlohmann-json'; Name = 'JSON for Modern C++'; Version = '3.11.3'
            License = 'MIT'; Source = 'https://github.com/nlohmann/json/tree/v3.11.3'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-json-schema-validator'; Name = 'Modern C++ JSON schema validator'; Version = '2.3.0'
            License = 'MIT'; Source = 'https://github.com/pboettch/json-schema-validator/tree/2.3.0'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-blake3'; Name = 'BLAKE3'; Version = '1.3.1'
            License = 'CC0-1.0 OR Apache-2.0'; Source = 'https://github.com/BLAKE3-team/BLAKE3/tree/1.3.1'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-miniz'; Name = 'miniz'; Version = '3.0.2'
            License = 'MIT'; Source = 'https://github.com/richgel999/miniz/tree/3.0.2'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-noto-sans-cjk'; Name = 'Noto Sans CJK SC'; Version = '2.004'
            License = 'OFL-1.1'; Source = 'https://github.com/notofonts/noto-cjk'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-material-symbols'; Name = 'Material Symbols (StatusBar subset)'; Version = 'bundled subset'
            License = 'Apache-2.0'; Source = 'https://github.com/google/material-design-icons'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-libarchive'; Name = 'libarchive'; Version = '3.8.11'
            License = 'BSD-2-Clause'; Source = 'https://github.com/libarchive/libarchive/tree/v3.8.11'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-liblzma'; Name = 'XZ Utils liblzma'; Version = '5.8.4'
            License = '0BSD'; Source = 'https://github.com/tukaani-project/xz/tree/v5.8.4'
        },
        [pscustomobject]@{
            Id = 'SPDXRef-Dependency-zlib'; Name = 'zlib'; Version = '1.4'
            License = 'Zlib'; Source = 'https://zlib.net/'
        }
    )
    switch ($Component) {
        'Runtime' { return $all }
        'Tools' { return @() }
        default { return @() }
    }
}

. (Join-Path $PSScriptRoot 'ABCFrameworkTools.ps1')
$abcArtifactBuild = if (Get-Variable BuildDirectory -ErrorAction SilentlyContinue) { $BuildDirectory } else { '.build/windows-vs2022' }
. (Resolve-ABCFrameworkTool 'tools/release_artifacts.ps1' -BuildDirectory $abcArtifactBuild) -BrandPascal 'Anomaly' -NamespaceBaseUri 'https://anomalynte.org/spdx' -DependencyProvider ${function:Get-AnomalySbomDependencies}
