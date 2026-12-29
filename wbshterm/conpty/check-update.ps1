#Requires -Version 5.1
<#
.SYNOPSIS
    Compares the ConPTY pinned in fetch.ps1 with the newest stable one on NuGet.

.DESCRIPTION
    Prints both versions. With -Issue it also opens a GitHub issue when the
    pinned one is behind, or brings the issue that is already open up to
    date; .github\workflows\conpty-update.yml runs it that way every week.
    -Issue needs the gh CLI, signed in or with GH_TOKEN set.
#>
[CmdletBinding()]
param(
    [switch]$Issue
)

$ErrorActionPreference = 'Stop'

$package = 'Microsoft.Windows.Console.ConPTY'
$titlePrefix = 'Update the bundled ConPTY to'

function Get-PinnedVersion {
    $fetch = Get-Content (Join-Path $PSScriptRoot 'fetch.ps1') -Raw
    if ($fetch -notmatch "\`$Version = '([\d.]+)'") { throw 'fetch.ps1 pins no $Version.' }

    return [version]$Matches[1]
}

function Get-LatestVersion {
    $url = "https://api.nuget.org/v3-flatcontainer/$($package.ToLowerInvariant())/index.json"
    $versions = (Invoke-RestMethod -Uri $url -UseBasicParsing).versions
    $stable = $versions | Where-Object { $_ -notmatch '-' } | ForEach-Object { [version]$_ }
    if (-not $stable) { throw "NuGet lists no stable $package." }

    return $stable | Sort-Object | Select-Object -Last 1
}

function Get-IssueBody([version]$Pinned, [version]$Latest) {
    return @"
wbshterm bundles ``$package`` **$Pinned**; NuGet has **$Latest**.

- Package: https://www.nuget.org/packages/$package/$Latest
- Release notes: https://github.com/microsoft/terminal/releases

To update:

1. Set ```$Version`` in ``wbshterm/conpty/fetch.ps1`` to ``$Latest``.
2. Run ``wbshterm/conpty/fetch.ps1``; it replaces the binaries and rewrites ``VERSION.txt``.
3. Build, run the tests, and try typing, resizing and a full-screen program in wbshterm.

_Opened by the ConPTY update workflow._
"@
}

function Get-OpenIssue {
    $found = gh issue list --state open --limit 200 --json number,title | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0) { throw 'gh issue list failed.' }

    return $found | Where-Object { $_.title.StartsWith($titlePrefix) } | Select-Object -First 1
}

function Publish-Issue([version]$Pinned, [version]$Latest) {
    $title = "$titlePrefix $Latest"
    $body = Get-IssueBody $Pinned $Latest
    $open = Get-OpenIssue

    if (-not $open) {
        $body | gh issue create --title $title --body-file -
    } elseif ($open.title -ne $title) {
        $body | gh issue edit $open.number --title $title --body-file -
    } else {
        Write-Host "Issue #$($open.number) already says so."
    }

    if ($LASTEXITCODE -ne 0) { throw 'gh could not write the issue.' }
}

$pinned = Get-PinnedVersion
$latest = Get-LatestVersion
Write-Host "pinned $pinned, latest stable $latest"

if ($latest -le $pinned) {
    Write-Host 'The bundled ConPTY is up to date.'
    return
}

Write-Host "Update available: set `$Version in fetch.ps1 to $latest and run it."
if ($Issue) { Publish-Issue $pinned $latest }
