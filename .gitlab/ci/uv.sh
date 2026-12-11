#!/bin/sh

set -e

readonly version="0.13.10"

case "$( uname -s )-$( uname -m )" in
    Linux-x86_64)
        shatool="sha256sum"
        sha256sum="bf65ac1a0af10f92c522d91ac096c7c0a39657647b155577e7836c2cbbb4526c"
        platform="x86_64-unknown-linux-gnu"
        ;;
    Darwin-arm64)
        shatool="shasum -a 256"
        sha256sum="e419bf07533bdbf48795fc793601c834dd79db57a8c49ce8e25cfe3a8639958d"
        platform="aarch64-apple-darwin"
        ;;
    Darwin-x86_64)
        shatool="shasum -a 256"
        sha256sum="153e03197588204c04fc4c81cc4bafbfa4280222a385e4ee36a87aeec0ae63b4"
        platform="x86_64-apple-darwin"
        ;;
    *)
        echo "Unrecognized platform $( uname -s )-$( uname -m )"
        exit 1
        ;;
esac
readonly shatool
readonly sha256sum
readonly platform

readonly filename="uv-$platform"
readonly tarball="$filename.tar.gz"

readonly url="https://github.com/astral-sh/uv/releases/download/$version/$tarball"

cd .gitlab

echo "$sha256sum  $tarball" > uv.sha256sum
curl -OL "$url"
$shatool --check uv.sha256sum
tar xzf "$tarball"
mv "$filename/uv" uv
rm -rf "$filename" "$tarball" uv.sha256sum
