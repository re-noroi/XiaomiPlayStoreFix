#!/bin/bash
set -euo pipefail

# Generate an ARM64 fixture without distributing a device's ART library.
tools="$ANDROID_HOME/ndk/$NDK_VERSION/toolchains/llvm/prebuilt/linux-x86_64/bin"
cc="$tools/aarch64-linux-android31-clang"
"$cc" -shared -nostdlib -x c -o build/outer.so - <<'EOF'
void _ZN3art11ClassLinker22FixupStaticTrampolinesEPNS_6ThreadENS_6ObjPtrINS_6mirror5ClassEEE(void) {}
void _ZN3art11ClassLinker14RegisterNativeEPNS_6ThreadEPNS_9ArtMethodEPKv(void) {}
void _ZN3art11ClassLinker16UnregisterNativeEPNS_6ThreadEPNS_9ArtMethodE(void) {}
EOF
"$cc" -shared -nostdlib -x c -o build/mini.so - <<'EOF'
void shorty(void) __asm__("_ZN3artL15GetMethodShortyEP7_JNIEnvP10_jmethodID.__uniq.1234");
void shorty(void) {}
void _ZN3art11ClassLinker26VisiblyInitializedCallback22MarkVisiblyInitializedEPNS_6ThreadE(void) {}
void art_quick_to_interpreter_bridge(void) {}
void art_quick_generic_jni_trampoline(void) {}
void _ZN3art11ClassLinker14RegisterNativeEPNS_6ThreadEPNS_9ArtMethodEPKv(void) {}
EOF

for src in native/third_party/xz/*.c; do
    gcc -O2 -DXZ_DEC_SINGLE -DXZ_USE_CRC64 -c "$src" -o "build/host-${src##*/}.o"
done
g++ -std=c++20 -Wall -Wextra -DXZ_USE_CRC64 tests/art_symbols_test.cpp build/host-*.o -o build/art_symbols_test
for check in crc32 crc64; do
    xz --check="$check" -c build/mini.so > build/mini.xz
    "$tools/llvm-objcopy" --add-section .gnu_debugdata=build/mini.xz build/outer.so build/art-fixture.so
    build/art_symbols_test build/art-fixture.so
done
