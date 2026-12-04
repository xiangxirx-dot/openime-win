$ErrorActionPreference = 'Stop'

# 部署目标只有一个真相来源：注册表里 InprocServer32 的默认值。
# 以前靠人记路径，往 build\、build\large-candidates\ 各放一份，结果加载的永远是旧的。
$registration = 'Registry::HKEY_CURRENT_USER\Software\Classes\CLSID\{D82DB557-F1DE-4FAD-9EB9-EC300FFC059A}\InprocServer32'
$target = (Get-Item -LiteralPath $registration).GetValue('')
if (!$target -or !(Test-Path -LiteralPath $target -PathType Leaf)) {
    throw "注册表没有指向一个存在的 DLL：$target"
}

$directory = Split-Path -Parent $target
$reload = Join-Path $directory 'reload\current.txt'

if (Test-Path -LiteralPath $reload) {
    # launcher + 版本包：新 DLL 不能直接盖 launcher，否则热重载链断掉。
    & (Join-Path $PSScriptRoot 'publish-reload.ps1')
    Write-Output "已通过 reload 机制发布，目标目录 $directory"
} elseif ([IO.Path]::GetFileName($target) -eq 'LocalPinyin.dll') {
    $build = Join-Path $PSScriptRoot 'build'
    foreach ($name in @('LocalPinyin.dll', 'rime.dll', 'rime-data', 'base-phrases.txt')) {
        Copy-Item -LiteralPath (Join-Path $build $name) -Destination $directory -Recurse -Force
    }
    Write-Output "已直接复制到 $directory（该目录没有 reload 结构）"
} else {
    throw "注册表指向了非 LocalPinyin.dll 的文件：$target"
}
