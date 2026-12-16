param(
    [string]$Target = "",
    [switch]$PluginOnly,
    [switch]$TestsOnly,
    [string]$AsioSdkDir = "",
    [string]$ClapDir = ""
)

$ErrorActionPreference = "Stop"
$xwin = "$env:USERPROFILE\.xwin"
$env:INCLUDE = "$xwin\crt\include;$xwin\sdk\include\ucrt;$xwin\sdk\include\um;$xwin\sdk\include\shared;$xwin\sdk\include\winrt;$xwin\sdk\include\cppwinrt"
$env:LIB = "$xwin\crt\lib\x86_64;$xwin\sdk\lib\ucrt\x86_64;$xwin\sdk\lib\um\x86_64"
$env:PATH = "C:\Program Files\LLVM\bin;$env:PATH"
$env:CC = "C:/Program Files/LLVM/bin/clang-cl.exe"
$env:CXX = "C:/Program Files/LLVM/bin/clang-cl.exe"
$env:RC = "C:/Program Files/LLVM/bin/llvm-rc.exe"
$env:LDFLAGS = "/NODEFAULTLIB:msvcrtd.lib /DEFAULTLIB:msvcrt.lib"

$juceLocal = "C:/Users/Alan/Development/OpenAM-SP/build/_deps/juce-src"
$buildPlugin = if ($TestsOnly) { "OFF" } else { "ON" }

$cmakeArgs = @(
    "-B", "build",
    "-G", "Ninja",
    "-DCMAKE_BUILD_TYPE=Release",
    "-DCMAKE_C_COMPILER=C:/Program Files/LLVM/bin/clang-cl.exe",
    "-DCMAKE_CXX_COMPILER=C:/Program Files/LLVM/bin/clang-cl.exe",
    "-DCMAKE_LINKER=C:/Program Files/LLVM/bin/lld-link.exe",
    "-DCMAKE_AR=C:/Program Files/LLVM/bin/llvm-lib.exe",
    "-DCMAKE_MT=C:/Program Files/LLVM/bin/llvm-mt.exe",
    "-DCMAKE_RC_COMPILER=C:/Program Files/LLVM/bin/llvm-rc.exe",
    "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc -fdelayed-template-parsing -Wno-delayed-template-parsing-in-cxx20",
    "-DCMAKE_EXE_LINKER_FLAGS=/machine:x64 /NODEFAULTLIB:msvcrtd.lib /DEFAULTLIB:msvcrt.lib",
    "-DCMAKE_SHARED_LINKER_FLAGS=/machine:x64 /NODEFAULTLIB:msvcrtd.lib /DEFAULTLIB:msvcrt.lib",
    "-DCMAKE_MODULE_LINKER_FLAGS=/machine:x64 /NODEFAULTLIB:msvcrtd.lib /DEFAULTLIB:msvcrt.lib",
    "-DSX240_BUILD_PLUGIN=$buildPlugin"
)
if ((Test-Path $juceLocal) -and (-not $TestsOnly)) {
    $cmakeArgs += "-DSX240_JUCE_DIR=$juceLocal"
}
if ($AsioSdkDir -ne "") {
    $cmakeArgs += "-DOPENAM_ASIO_SDK_DIR=$AsioSdkDir"
}
if ($ClapDir -ne "") {
    $cmakeArgs += "-DOPENAM_CLAP_DIR=$ClapDir"
}

& cmake @cmakeArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($Target -ne "") {
    & cmake --build build --target $Target
} else {
    & cmake --build build
}
exit $LASTEXITCODE
