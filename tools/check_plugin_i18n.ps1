# Product compatibility entry point; validation lives in the shared framework.
param([string[]]$Plugin)
. (Join-Path $PSScriptRoot 'ABCFrameworkTools.ps1')
$abcTool = Resolve-ABCFrameworkTool 'tools/check_plugin_i18n.ps1'
& $abcTool -ProductRoot (Split-Path -Parent $PSScriptRoot) -BrandPrefix 'anomaly' -BrandPascal 'Anomaly' -Plugin $Plugin -DataOnly @{BetterPose=@('retarget/*','mmd_morph_map.hpp')}
exit $LASTEXITCODE
