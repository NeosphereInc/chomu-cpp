# Makes the add-on's download for Windows: a zip with `addons\chomu`, to unzip
# into a game. Its library runs on 64-bit Windows 10 and 11, and needs nothing
# but Windows itself.
#   godot\release-windows.ps1 ngtcp2-1.27.0.tar.xz openssl-4.1.1.tar.gz -Godot C:\path\to\Godot.exe -Zip chomu-godot-windows.zip
# The two archives are the sources of ngtcp2 and OpenSSL, as their projects
# publish them. sources.txt has their checksums. Godot is 4.3 or later.
#
# Run it in the "x64 Native Tools Command Prompt" of Visual Studio 2022, with
# Perl on the PATH. NASM on the PATH gives OpenSSL its assembly code. The zip needs it.
# It needs a tar that reads .xz files, which Windows 11 has.
#
# With -Libraries, the static libraries and their headers stay in that folder,
# for a C++ game to build with. Without -Zip, the script makes only those.
param(
  [Parameter(Mandatory)][string]$Ngtcp2,
  [Parameter(Mandatory)][string]$OpenSsl,
  [string]$Godot,
  [string]$Zip,
  [string]$Libraries
)
$ErrorActionPreference = 'Stop'

# Runs a program and stops the script if it fails.
function Run {
  $program, $rest = $args
  & $program @rest
  if ($LASTEXITCODE -ne 0) { throw "$program failed" }
}

# The archive's line in sources.txt, if the archive is the expected one.
function Check($archive, $name) {
  $line = Get-Content "$PSScriptRoot\sources.txt" | Where-Object { $_ -match " $name-" }
  if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne ($line -split ' ')[0]) { throw "$archive is not the expected archive" }
  $line
}

if (-not (Get-Command cl -ErrorAction SilentlyContinue)) { throw 'cl is not on the PATH. Use the x64 Native Tools Command Prompt.' }
if ($Zip -and -not $Godot) { throw '-Zip needs -Godot.' }
$root = Split-Path $PSScriptRoot
$start = Get-Location
if ($Godot) { $Godot = (Resolve-Path $Godot).Path }
$Ngtcp2 = (Resolve-Path $Ngtcp2).Path
$OpenSsl = (Resolve-Path $OpenSsl).Path
$ngtcp2Line = Check $Ngtcp2 'ngtcp2'
$null = Check $OpenSsl 'openssl'
$work = Join-Path ([IO.Path]::GetTempPath()) "chomu-$([guid]::NewGuid().ToString('N').Substring(0, 8))"
if (-not $Libraries) { $Libraries = "$work\libraries" }
$Libraries = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Libraries)
$null = New-Item -ItemType Directory -Force "$work\openssl", "$work\ngtcp2", "$Libraries\include\ngtcp2", "$Libraries\lib"

try {
  Run tar -xf $OpenSsl -C "$work\openssl" --strip-components 1
  Run tar -xf $Ngtcp2 -C "$work\ngtcp2" --strip-components 1

  # OpenSSL, without what the SDK never uses. Its folders for settings stay the
  # usual ones in Program Files, and the SDK reads no settings from them.
  Push-Location "$work\openssl"
  $assembly = @()
  if (-not (Get-Command nasm -ErrorAction SilentlyContinue)) {
    if ($Zip) { throw 'The download needs NASM on the PATH, for the fast and safe encryption code of OpenSSL.' }
    Write-Host 'NASM is not on the PATH, so OpenSSL is built without its assembly code.'
    $assembly = @('no-asm')
  }
  Run perl Configure VC-WIN64A no-shared no-tests no-docs no-apps no-module no-legacy no-comp no-dtls no-ui-console `
    no-autoload-config @assembly
  Run nmake /nologo /S build_libs
  Pop-Location
  Copy-Item -Recurse -Force "$work\openssl\include\openssl" "$Libraries\include"
  Copy-Item "$work\openssl\libssl.lib", "$work\openssl\libcrypto.lib" "$Libraries\lib"

  # ngtcp2 needs no settings of its own on Windows, only its version.
  Push-Location "$work\ngtcp2"
  if ($ngtcp2Line -notmatch 'ngtcp2-(\d+)\.(\d+)\.(\d+)') { throw 'sources.txt has no ngtcp2 version.' }
  $version = '{0}.{1}.{2}' -f $Matches[1], $Matches[2], $Matches[3]
  $number = '0x{0:x2}{1:x2}{2:x2}' -f [int]$Matches[1], [int]$Matches[2], [int]$Matches[3]
  (Get-Content lib\includes\ngtcp2\version.h.in) -replace '@PACKAGE_VERSION@', $version `
    -replace '@PACKAGE_VERSION_NUM@', $number | Set-Content -Encoding ascii lib\includes\ngtcp2\version.h
  Run cl /nologo /c /MP /O2 /MT /w /std:c11 /DNGTCP2_STATICLIB /DBUILDING_NGTCP2 /Ilib\includes /Ilib /Icrypto\includes `
    /Icrypto "/I$Libraries\include" lib\*.c crypto\shared.c crypto\ossl\ossl.c
  Run lib /nologo "/OUT:$Libraries\lib\ngtcp2.lib" *.obj
  Pop-Location
  Copy-Item "$work\ngtcp2\lib\includes\ngtcp2\*.h", "$work\ngtcp2\crypto\includes\ngtcp2\*.h" "$Libraries\include\ngtcp2"

  if ($Zip) {
    $Zip = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Zip)
    $addon = "$work\zip\addons\chomu"
    $null = New-Item -ItemType Directory "$addon\licenses", "$work\objects"
    # Godot writes out its own C interface.
    Start-Process -FilePath $Godot -ArgumentList '--headless', '--dump-gdextension-interface', '--quit' `
      -WorkingDirectory $work -Wait -NoNewWindow
    if (-not (Test-Path "$work\gdextension_interface.h")) { throw 'Godot did not write its interface.' }

    Push-Location $root
    Run cl '@msvc.rsp' /O2 /MP /LD "/I$work" "/I$Libraries\include" godot\*.cpp src\*.cpp "/Fo$work/objects/" `
      "/Fe$addon\libchomu_godot.windows.x86_64.dll" /link /NOLOGO "/IMPLIB:$work\objects\unused.lib" `
      "/LIBPATH:$Libraries\lib" ngtcp2.lib libssl.lib libcrypto.lib `
      ws2_32.lib winhttp.lib bcrypt.lib crypt32.lib advapi32.lib user32.lib gdi32.lib
    Pop-Location
    Copy-Item "$PSScriptRoot\chomu.gdextension" $addon
    Copy-Item "$PSScriptRoot\README-download.md" "$addon\README.md"
    Copy-Item "$root\LICENSE", "$root\NOTICE" "$addon\licenses"
    Copy-Item "$work\openssl\LICENSE.txt" "$addon\licenses\OpenSSL.txt"
    Copy-Item "$work\ngtcp2\COPYING" "$addon\licenses\ngtcp2.txt"
    if (Test-Path $Zip) { Remove-Item $Zip }
    Run tar -a -cf $Zip -C "$work\zip" addons
  }
} finally {
  Set-Location $start
  Remove-Item -Recurse -Force $work
}
