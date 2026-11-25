$erroractionpreference = "stop"

$version = "0.13.10"

if ("$env:PROCESSOR_ARCHITECTURE" -eq "AMD64") {
    $sha256sum = "297b3881fe1adfb922becc2c1613202abb41dc83ea5ff43d472aa087ca1f8683"
    $filename = "uv-x86_64-pc-windows-msvc"
} elseif ("$env:PROCESSOR_ARCHITECTURE" -eq "ARM64") {
    $sha256sum = "f223bcd3fa010174ffeeb885cc1d5334bb81388640c65baa5b8b42b47017337e"
    $filename = "uv-aarch64-pc-windows-msvc"
} else {
    throw ('unknown PROCESSOR_ARCHITECTURE: ' + "$env:PROCESSOR_ARCHITECTURE")
}

$tarball = "$filename.zip"

$outdir = $pwd.Path
$outdir = "$outdir\.gitlab"
$ProgressPreference = "SilentlyContinue"
Invoke-WebRequest -Uri "https://github.com/astral-sh/uv/releases/download/$version/$tarball" -OutFile "$outdir\$tarball"
$hash = Get-FileHash "$outdir\$tarball" -Algorithm SHA256
if ($hash.Hash -ne $sha256sum) {
    throw "Wrong hash while downloading uv https://github.com/astral-sh/uv/releases/download/$version/$tarball!"
    exit 1
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::ExtractToDirectory("$outdir\$tarball", "$outdir\uv-bin")
Move-Item -Force "$outdir\uv-bin\uv.exe" "$outdir\uv.exe"
Remove-Item -Recurse -Force "$outdir\uv-bin", "$outdir\$tarball"
