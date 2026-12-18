param(
    [string]$RuntimeDirectory = '.\Anomaly',
    [string]$Output = ".\anomaly-diagnostics-$((Get-Date).ToString('yyyyMMdd-HHmmss')).zip"
)

. (Join-Path $PSScriptRoot 'ABCFrameworkTools.ps1')
$abcTool = Resolve-ABCFrameworkTool 'tools/collect_diagnostics.ps1'
& $abcTool -BrandPrefix 'anomaly' -GameId 'nte' -RuntimeDirectory $RuntimeDirectory -Output $Output
exit $LASTEXITCODE
