# 编译主机侧 UI 桩（MinGW 32 位 gcc/ld + 无 CRT 方式），输出 tests/ui/ui_harness.dll
$ErrorActionPreference = 'Stop'
$Main = (Resolve-Path (Join-Path $PSScriptRoot '..\..\firmware\main')).Path
$Build = Join-Path $PSScriptRoot 'build'
New-Item -ItemType Directory -Force -Path $Build | Out-Null
$GccInc = (& gcc -print-file-name=include).Trim()
$GccLib = (& gcc -print-libgcc-file-name).Trim()
$Common = @('-std=c11','-O0','-nostdinc','-fno-builtin','-fno-stack-protector','-w','-c',
  "-I$Main","-I$Main\ui","-I$Main\gfx","-I$Main\fonts","-I$PSScriptRoot\stub",'-isystem',$GccInc)
foreach ($pair in @(@((Join-Path $Main 'gfx\gfx.c'),'gfx.o'), @((Join-Path $Main 'fonts\fonts.c'),'fonts.o'), @((Join-Path $PSScriptRoot 'harness.c'),'harness.o'))) {
  & gcc @Common $pair[0] -o (Join-Path $Build $pair[1])
  if ($LASTEXITCODE -ne 0) { throw "gcc 编译失败: $($pair[0])" }
}
& ld -shared -e 0 --image-base=0x10000000 -o (Join-Path $PSScriptRoot 'ui_harness.dll') (Join-Path $Build 'harness.o') (Join-Path $Build 'gfx.o') (Join-Path $Build 'fonts.o') $GccLib
if ($LASTEXITCODE -ne 0) { throw 'ld 链接失败' }
Write-Output ('已生成 ' + (Join-Path $PSScriptRoot 'ui_harness.dll'))
