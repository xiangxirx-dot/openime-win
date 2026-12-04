$ErrorActionPreference = 'Stop'
$registration = 'Registry::HKEY_CURRENT_USER\Software\Classes\CLSID\{D82DB557-F1DE-4FAD-9EB9-EC300FFC059A}\InprocServer32'
$launcher = (Get-Item -LiteralPath $registration).GetValue('')
if ([IO.Path]::GetFileName($launcher) -ne 'LocalPinyin.dll' -or !(Test-Path -LiteralPath $launcher -PathType Leaf)) {
    throw 'OpenIME registration does not point to a launcher DLL.'
}

$build = Join-Path $PSScriptRoot 'build'
$reload = Join-Path (Split-Path -Parent $launcher) 'reload'
$version = [Guid]::NewGuid().ToString('N')
$package = Join-Path $reload $version
New-Item -ItemType Directory -Path $package | Out-Null
foreach ($name in @('LocalPinyin.dll', 'rime.dll', 'rime-data', 'base-phrases.txt', 'LICENSE-librime.txt', 'version-info.txt')) {
    Copy-Item -LiteralPath (Join-Path $build $name) -Destination $package -Recurse
}

# Publish the pointer only after every file of the new generation is in place.
$pointer = Join-Path $reload 'current.txt'
$pending = Join-Path $reload "$version.txt"
[IO.File]::WriteAllText($pending, $version, [Text.Encoding]::ASCII)
if (Test-Path -LiteralPath $pointer) {
    [IO.File]::Replace($pending, $pointer, [NullString]::Value)
} else {
    [IO.File]::Move($pending, $pointer)
}
Write-Output "OpenIME version published: $version"
