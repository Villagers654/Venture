# Send one zip to SignPath and wait for the signed zip (docs/WINDOWS_SIGNING.md).
# The API token comes from SIGNPATH_API_TOKEN and the organization from SIGNPATH_ORGANIZATION_ID;
# the project's default artifact configuration signs every .exe and .dll in the zip.
param(
  [Parameter(Mandatory)][string]$InputZip,
  [Parameter(Mandatory)][string]$OutputZip,
  [Parameter(Mandatory)][string]$Policy,
  [string]$Project = "Venture"
)
$ErrorActionPreference = "Stop"
if (-not $env:SIGNPATH_API_TOKEN) { throw "SIGNPATH_API_TOKEN is not set (the repository secret)" }
if (-not $env:SIGNPATH_ORGANIZATION_ID) { throw "SIGNPATH_ORGANIZATION_ID is not set (the repository variable)" }
if (-not (Get-Module -ListAvailable -Name SignPath)) {
  Install-Module -Name SignPath -Scope CurrentUser -Force -Repository PSGallery
}
Import-Module SignPath
$description = "${env:GITHUB_REPOSITORY} ${env:GITHUB_REF_NAME} run ${env:GITHUB_RUN_ID}: $(Split-Path -Leaf $InputZip)"
Submit-SigningRequest `
  -InputArtifactPath $InputZip `
  -ApiToken $env:SIGNPATH_API_TOKEN `
  -OrganizationId $env:SIGNPATH_ORGANIZATION_ID `
  -ProjectSlug $Project `
  -SigningPolicySlug $Policy `
  -Description $description `
  -OutputArtifactPath $OutputZip `
  -WaitForCompletion `
  -WaitForCompletionTimeoutInSeconds 3600 `
  -Force
