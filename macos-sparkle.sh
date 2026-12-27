#!/bin/sh
# Adds Sparkle to Reckon.app, so that released copies can update themselves.
# Without it the app runs the same and has no Check for Updates menu item.
set -eu
version=2.11.1
mkdir -p deps/sparkle
curl -fsSL --retry 3 --max-time 300 -o deps/sparkle.tar.xz "https://github.com/sparkle-project/Sparkle/releases/download/$version/Sparkle-$version.tar.xz"
echo "d1ab0b72bb04127d1bc3c530a65521a69399149c772d18937e4b5a18a73ade98  deps/sparkle.tar.xz" | shasum -a 256 -c -
tar -xf deps/sparkle.tar.xz -C deps/sparkle

framework=Reckon.app/Contents/Frameworks/Sparkle.framework
rm -rf "$framework"
mkdir -p Reckon.app/Contents/Frameworks
cp -R deps/sparkle/Sparkle.framework "$framework"
# Only sandboxed apps use the XPC services, and only compilers use the headers.
for unused in XPCServices Headers PrivateHeaders Modules; do rm -rf "${framework:?}/$unused" "$framework/Versions/B/$unused"; done
cp deps/sparkle/LICENSE "$framework/Versions/B/Resources/LICENSE"
