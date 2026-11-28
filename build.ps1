#Requires -Version 7.2
[CmdletBinding()]
param(
    [string] $FoobarSdk = (Join-Path $PSScriptRoot '..\sdk'),
    [string] $MSBuild,
    [switch] $Release
)

$ErrorActionPreference = 'Stop'
$FoobarSdk = (Resolve-Path -LiteralPath $FoobarSdk).Path

if (!$MSBuild) {
    $available = Get-Command MSBuild.exe -ErrorAction SilentlyContinue
    if ($available) {
        $MSBuild = $available.Source
    } else {
        $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
        if (Test-Path -LiteralPath $vswhere) {
            $MSBuild = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\Current\Bin\MSBuild.exe' |
                Select-Object -First 1
        }
    }
}
if (!$MSBuild) {
    throw 'MSBuild was unavailable. Install Visual Studio 2026 C++ Build Tools or pass -MSBuild.'
}

$project = Join-Path $PSScriptRoot 'foo_retrowave.vcxproj'
$build = Join-Path $PSScriptRoot 'build'
$generated = Join-Path $build 'generated'
[void] [IO.Directory]::CreateDirectory($generated)
$template = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'third_party/libbinio/src/binio.h.in'))
$header = $template.Replace('@ENABLE_STRING@', '1').Replace('@ENABLE_IOSTREAM@', '0').Replace('@ISO_STDLIB@', '1').Replace('@WITH_MATH@', '1').Replace('@TYPE_INT@', 'long long').Replace('@TYPE_FLOAT@', 'long double')
$headerPath = Join-Path $generated 'binio.h'
if (!(Test-Path -LiteralPath $headerPath) -or [IO.File]::ReadAllText($headerPath) -cne $header) {
    [IO.File]::WriteAllText($headerPath, $header)
}

$platforms = [ordered] @{ Win32 = 'foo_retrowave.dll'; x64 = 'x64/foo_retrowave.dll' }
if ($Release) {
    $platforms['ARM64EC'] = 'arm64ec/foo_retrowave.dll'
}

foreach ($platform in $platforms.Keys) {
    & $MSBuild $project /m /v:minimal "/p:Configuration=Release;Platform=$platform;PlatformToolset=v145;FoobarSdk=$FoobarSdk"
    if ($LASTEXITCODE) {
        throw "The $platform build failed with exit code $LASTEXITCODE."
    }
}

function Write-Zip($destination, $files) {
    $temporary = Join-Path (Split-Path -Parent $destination) ([guid]::NewGuid().ToString() + '.zip')
    try {
        $zip = [IO.Compression.ZipFile]::Open($temporary, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($entry in $files.GetEnumerator()) {
                [void] [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $entry.Value, $entry.Key)
            }
        } finally {
            $zip.Dispose()
        }
        [IO.File]::Move($temporary, $destination, $true)
    } finally {
        [IO.File]::Delete($temporary)
    }
}

$componentFiles = [ordered] @{}
foreach ($platform in $platforms.Keys) {
    $componentFiles[$platforms[$platform]] = Join-Path $build "$platform/foo_retrowave.dll"
}
$componentFiles['licenses/foo_retrowave/LICENSE'] = Join-Path $PSScriptRoot 'LICENSE'
$libraryNotices = 'adplug/COPYING', 'adplug/AUTHORS', 'libbinio/COPYING', 'libbinio/AUTHORS', 'zlib/LICENSE'
foreach ($notice in $libraryNotices) {
    $componentFiles["licenses/$notice"] = Join-Path $PSScriptRoot "third_party/$notice"
}
foreach ($notice in 'sdk-license.txt', 'pfc/pfc-license.txt') {
    $componentFiles["licenses/foobar2000/$notice"] = Join-Path $FoobarSdk $notice
}

$destination = $build
if ($Release) {
    $destination = Join-Path $build 'release'
    [void] [IO.Directory]::CreateDirectory($destination)

    $sourceFiles = [ordered] @{}
    foreach ($name in 'LICENSE', 'README.md', 'build.ps1', 'foo_retrowave.vcxproj') {
        $sourceFiles["foo_retrowave/$name"] = Join-Path $PSScriptRoot $name
    }
    foreach ($file in Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'docs/screenshots') -File -Filter '*.png') {
        $sourceFiles["foo_retrowave/docs/screenshots/$($file.Name)"] = $file.FullName
    }
    foreach ($notice in $libraryNotices) {
        $sourceFiles["foo_retrowave/third_party/$notice"] = Join-Path $PSScriptRoot "third_party/$notice"
    }

    [xml] $projectXml = Get-Content -LiteralPath $project
    $adplugPath = '$(AdPlugSource)\'
    foreach ($item in $projectXml.Project.ItemGroup.ClCompile) {
        if ($item.Include -and $item.Include.StartsWith($adplugPath, [StringComparison]::Ordinal)) {
            $name = $item.Include.Substring($adplugPath.Length)
            $sourceFiles["foo_retrowave/third_party/adplug/src/$name"] = Join-Path $PSScriptRoot "third_party/adplug/src/$name"
        }
    }

    foreach ($folder in 'src', 'third_party/adplug/src', 'third_party/libbinio/src', 'third_party/zlib') {
        foreach ($file in Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot $folder) -File) {
            $include = switch ($folder) {
                'src' { $file.Extension -in '.cpp', '.h', '.rc', '.ico' }
                'third_party/adplug/src' { $file.Extension -eq '.h' -and $file.Name -notin 'depack.h', 'a2m-v2.h', 'jbm.h', 'nemuopl.h', 'nukedopl.h' }
                default { $file.Extension -in '.c', '.cpp', '.h' -or $file.Name -eq 'binio.h.in' }
            }
            if ($include) {
                $sourceFiles["foo_retrowave/$folder/$($file.Name)"] = $file.FullName
            }
        }
    }

    foreach ($name in 'sdk-license.txt', 'sdk-readme.html') {
        $sourceFiles["sdk/$name"] = Join-Path $FoobarSdk $name
    }
    foreach ($folder in 'foobar2000/SDK', 'foobar2000/foobar2000_component_client', 'foobar2000/shared', 'pfc') {
        foreach ($file in Get-ChildItem -LiteralPath (Join-Path $FoobarSdk $folder) -File) {
            if ($file.Extension -in '.c', '.cpp', '.h', '.hpp', '.inl', '.vcxproj', '.filters', '.props', '.rc', '.txt' -or
                $file.Name -in 'shared-Win32.lib', 'shared-x64.lib', 'shared-ARM64EC.lib') {
                $sourceFiles["sdk/$folder/$($file.Name)"] = $file.FullName
            }
        }
    }

    $source = Join-Path $destination 'foo_retrowave-source.zip'
    Write-Zip $source $sourceFiles
    Write-Output $source
}

$package = Join-Path $destination 'foo_retrowave.fb2k-component'
Write-Zip $package $componentFiles
Write-Output $package
