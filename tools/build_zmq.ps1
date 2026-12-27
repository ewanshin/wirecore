# Builds the libzmq submodule (static) for the hand-maintained Visual Studio solution and installs it to
#   third_party\_install\libzmq\<Configuration>\   (lib\libzmq.lib, include\zmq.h)
# Run once on a new machine, and again after changing the libzmq submodule version.
# The CMake presets do not need this: they build libzmq from source as a subproject.
# Keep the options equal to the root CMakeLists.txt.
#
# 손으로 관리하는 Visual Studio 솔루션을 위해 libzmq 서브모듈(정적)을 빌드해 다음에 설치한다.
#   third_party\_install\libzmq\<Configuration>\   (lib\libzmq.lib, include\zmq.h)
# 새 머신에서 한 번 실행하고, libzmq 서브모듈 버전을 바꾼 뒤에 다시 실행한다.
# CMake 프리셋에는 필요 없다. 프리셋은 libzmq를 하위 프로젝트로 소스에서 빌드한다.
# 옵션은 루트 CMakeLists.txt와 같게 유지한다.
param(
    [string[]]$Configurations = @('Debug', 'Release'),
    [string]$Generator = 'Visual Studio 17 2022',
    [string]$Toolset = 'v143'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$src = Join-Path $root 'third_party\libzmq'
$build = Join-Path $root 'third_party\_build\libzmq'

if (-not (Test-Path (Join-Path $src 'CMakeLists.txt'))) {
    throw "libzmq submodule is missing. Run: git submodule update --init --recursive"
}

# CMake 4 rejects libzmq's cmake_minimum_required(2.8.12) without this.
# CMake 4는 이 설정이 없으면 libzmq의 cmake_minimum_required(2.8.12)를 거부한다.
$policy = @()
if ((cmake --version | Select-Object -First 1) -match '(\d+)\.\d+\.\d+' -and [int]$Matches[1] -ge 4) {
    $policy = @('-DCMAKE_POLICY_VERSION_MINIMUM=3.5')
}

foreach ($cfg in $Configurations) {
    $prefix = Join-Path $root "third_party\_install\libzmq\$cfg"
    Write-Host "=== libzmq $cfg -> $prefix"

    cmake -S $src -B $build -G $Generator -A x64 -T $Toolset @policy `
        "-DCMAKE_INSTALL_PREFIX=$prefix" `
        -DBUILD_SHARED=OFF `
        -DBUILD_STATIC=ON `
        -DBUILD_TESTS=OFF `
        -DZMQ_BUILD_TESTS=OFF `
        -DWITH_DOCS=OFF `
        -DENABLE_CURVE=OFF `
        -DWITH_LIBSODIUM=OFF `
        -DENABLE_DRAFTS=OFF `
        -DENABLE_PRECOMPILED=OFF `
        -DENABLE_CPACK=OFF `
        -DENABLE_CLANG=OFF `
        -DWITH_PERF_TOOL=OFF `
        -DWITH_LIBBSD=OFF
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($cfg)" }

    # The installed file name carries the toolset, so remove old ones before installing.
    # 설치되는 파일 이름에 툴셋이 들어가므로 설치 전에 옛 파일을 지운다.
    $lib = Join-Path $prefix 'lib'
    if (Test-Path $lib) { Remove-Item (Join-Path $lib 'libzmq*.lib') -Force }

    cmake --build $build --config $cfg --target install --parallel
    if ($LASTEXITCODE -ne 0) { throw "cmake build failed ($cfg)" }

    # wirecore.props links one fixed name.
    # wirecore.props는 고정된 이름 하나를 링크한다.
    $installed = @(Get-ChildItem (Join-Path $lib 'libzmq*.lib'))
    if ($installed.Count -ne 1) { throw "expected one libzmq*.lib in $lib, found $($installed.Count)" }
    Copy-Item $installed[0].FullName (Join-Path $lib 'libzmq.lib')
    Write-Host "=== installed $($installed[0].Name) as libzmq.lib"
}
