param(
    [string]$WdkRoot,
    [string]$BuildDirectory = (Join-Path $env:TEMP 'MagicKeyboardNative-build'),
    [switch]$Test
)

$ErrorActionPreference = 'Stop'
$projectRoot = $PSScriptRoot
$buildRoot = [IO.Path]::GetFullPath($BuildDirectory)
New-Item -ItemType Directory -Force -Path $buildRoot | Out-Null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio Build Tools with C++ and a Windows SDK is required.' }
$installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$installation) { throw 'The MSVC x64 compiler was not found.' }
$environmentScript = Join-Path $installation 'VC\Auxiliary\Build\vcvars64.bat'
$variables = & $env:ComSpec /d /c "call `"$environmentScript`" >nul && set"
if ($LASTEXITCODE) { throw 'Could not initialize the compiler environment.' }
foreach ($line in $variables) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
}

function Run-Compiler {
    param([string]$Tool, [string[]]$ToolArguments)
    & $Tool @ToolArguments
    if ($LASTEXITCODE) { throw "$Tool failed with exit code $LASTEXITCODE." }
}

Push-Location $buildRoot
try {
    $source = Join-Path $projectRoot 'src'
    Run-Compiler 'rc.exe' @('/nologo', "/I$source", "/fo$buildRoot\app.res", "$source\app.rc")
    $appArguments = @('/nologo', '/W4', '/WX', '/EHsc', '/std:c++17', '/utf-8', '/MT', '/O2', '/guard:cf',
        '/DUNICODE', '/D_UNICODE', '/D_WIN32_WINNT=0x0A00', "/I$source",
        "$source\app.cpp", "$source\devices.cpp", "$source\actions.cpp", "$buildRoot\app.res",
        "/Fe$projectRoot\MagicKeyboardNative.exe", '/link', '/SUBSYSTEM:WINDOWS', '/DYNAMICBASE', '/NXCOMPAT', '/CETCOMPAT')
    Run-Compiler 'cl.exe' $appArguments
    if ($Test) {
        Run-Compiler 'cl.exe' @('/nologo', '/W4', '/WX', '/EHsc', '/std:c++17', '/utf-8', '/MT', '/O2',
            "$source\engine_tests.cpp", "/Fe$buildRoot\EngineTests.exe")
        Run-Compiler "$buildRoot\EngineTests.exe" @()
    }
    if ($WdkRoot) {
        $kit = [IO.Path]::GetFullPath($WdkRoot)
        $version = '10.0.26100.0'
        $unsigned = Join-Path $projectRoot 'driver\unsigned'
        New-Item -ItemType Directory -Force -Path $unsigned | Out-Null
        Run-Compiler 'cl.exe' @('/nologo', '/c', '/TC', '/std:c17', '/W4', '/WX', '/external:anglebrackets', '/external:W0', '/utf-8', '/O2', '/kernel', '/GS', '/Zp8', '/guard:cf',
            '/D_AMD64_', '/DAMD64', '/D_WIN64', '/D_WIN32_WINNT=0x0A00', '/DNTDDI_VERSION=0x0A000000',
            '/DPOOL_NX_OPTIN=1', '/DKMDF_VERSION_MAJOR=1', '/DKMDF_VERSION_MINOR=15',
            "/I$kit\Include\$version\km", "/I$kit\Include\$version\shared", "/I$kit\Include\wdf\kmdf\1.15",
            "/I$source", "$source\driver.c", "/Fo$buildRoot\driver.obj")
        Run-Compiler 'link.exe' @('/NOLOGO', '/DRIVER', '/SUBSYSTEM:NATIVE,10.00', '/ENTRY:FxDriverEntry', '/NODEFAULTLIB',
            '/DYNAMICBASE', '/NXCOMPAT', '/INTEGRITYCHECK', '/OPT:REF', '/OPT:ICF', '/RELEASE', '/GUARD:CF',
            "/OUT:$unsigned\MknFilter.sys", "$buildRoot\driver.obj",
            "/LIBPATH:$kit\Lib\$version\km\x64", "/LIBPATH:$kit\Lib\wdf\kmdf\x64\1.15",
            'ntoskrnl.lib', 'hal.lib', 'wmilib.lib', 'BufferOverflowK.lib', 'WdfDriverEntry.lib', 'WdfLdr.lib')
        Copy-Item -LiteralPath "$projectRoot\driver\MknFilter.inf" -Destination "$unsigned\MknFilter.inf" -Force
        Run-Compiler "$kit\bin\$version\x86\Inf2Cat.exe" @("/driver:$unsigned", '/os:10_X64', '/uselocaltime')
        Write-Output 'The driver package is unsigned and awaits driver signing and hardware validation.'
    }
} finally {
    Pop-Location
}
