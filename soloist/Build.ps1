# Windows packaging step. Only the selected worker sources are compiled.
[CmdletBinding()]
param([string]$Destination = (Join-Path $PSScriptRoot 'out'))
$ErrorActionPreference = 'Stop'
$fx = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319'
$csc = Join-Path $fx 'csc.exe'
if (!(Test-Path -LiteralPath $csc -PathType Leaf)) { throw 'The .NET Framework x64 compiler is required.' }
$stage = Join-Path ([IO.Path]::GetTempPath()) ('soloist-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    $exe = Join-Path $stage 'Soloist.Native.exe'
    $options = @('/nologo','/noconfig','/nostdlib+','/target:winexe','/platform:x64','/optimize+',"/out:$exe")
    foreach ($name in 'mscorlib','System','System.Core','System.Runtime.Serialization','System.Xml') {
        $options += "/r:$fx\$name.dll"
    }
    foreach ($name in 'Automatic','Endpoint','LocalPlayer','MenuEvents','Mixer','Policy','Profile','ProfileTests','Settings','Worker') {
        $options += Join-Path $PSScriptRoot "$name.cs"
    }
    & $csc @options
    if ($LASTEXITCODE -ne 0) { throw 'Soloist compilation failed.' }
    $test = Start-Process -FilePath $exe -ArgumentList '--self-test' -PassThru -Wait
    if ($test.ExitCode -ne 0) {
        $details = Join-Path $stage 'SelfTestFailed.txt'
        if (Test-Path -LiteralPath $details) { Get-Content -LiteralPath $details | Write-Host }
        throw 'Soloist self-test failed.'
    }
    New-Item -ItemType Directory -Force -Path $Destination | Out-Null
    Copy-Item -LiteralPath $exe -Destination $Destination -Force
    Write-Host "Soloist worker self-test passed. Output in $Destination"
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
