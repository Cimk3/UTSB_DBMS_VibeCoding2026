param(
    [switch]$WithGui,
    [string]$QtRoot = '',
    [string]$Compiler = ''
)
$ErrorActionPreference = 'Stop'
$projectRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$buildDir = Join-Path $PSScriptRoot $(if ($WithGui) { 'build-qt' } else { 'build' })
$configure = @('-S', $projectRoot, '-B', $buildDir, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Debug')
$previousPath = $env:PATH
try {
    if ($WithGui) {
        $configure += '-DMINIDB_BUILD_GUI=ON'
        if ($QtRoot) {
            $configure += "-DCMAKE_PREFIX_PATH=$QtRoot"
            $env:PATH = "$QtRoot/bin;$env:PATH"
        }
        if ($Compiler) {
            $configure += "-DCMAKE_CXX_COMPILER=$Compiler"
            $env:PATH = "$(Split-Path -Parent $Compiler);$env:PATH"
        }
    } else { $configure += '-DMINIDB_BUILD_GUI=OFF' }
    & cmake @configure
    if ($LASTEXITCODE) { throw 'CMake configure failed' }
    & cmake --build $buildDir --parallel 4
    if ($LASTEXITCODE) { throw 'Build failed' }
    & ctest --test-dir $buildDir --output-on-failure
    if ($LASTEXITCODE) { throw 'Tests failed' }
} finally { $env:PATH = $previousPath }
