#!/bin/bash
set -euo pipefail

# Generate an ARM64 fixture without distributing a device's ART library.
tools="$ANDROID_HOME/ndk/$NDK_VERSION/toolchains/llvm/prebuilt/linux-x86_64/bin"
cc="$tools/aarch64-linux-android31-clang"
cat > build/outer.c <<'EOF'
void _ZN3art6Thread14CurrentFromGdbEv(void) {}
void _ZN3art6mirror5Class13GetDescriptorEPNSt3__112basic_stringIcNS2_11char_traitsIcEENS2_9allocatorIcEEEE(void) {}
void _ZN3art6mirror5Class11GetClassDefEv(void) {}
void _ZN3art6mirror5Class9SetStatusENS_6HandleIS1_EENS_11ClassStatusEPNS_6ThreadE(void) {}
void _ZN3art16ScopedSuspendAllC2EPKcb(void) {}
void _ZN3art16ScopedSuspendAllD2Ev(void) {}
void _ZN3art2gc23ScopedGCCriticalSectionC2EPNS_6ThreadENS0_7GcCauseENS0_13CollectorTypeE(void) {}
void _ZN3art2gc23ScopedGCCriticalSectionD2Ev(void) {}
void _ZN3art3jit12JitCodeCache18MoveObsoleteMethodEPNS_9ArtMethodES3_(void) {}
#ifndef NO_COLLECTION
void _ZN3art3jit12JitCodeCache12DoCollectionEPNS_6ThreadE(void) {}
#endif
#ifdef LEGACY
void _ZN3art3jit12JitCodeCache19GarbageCollectCacheEPNS_6ThreadE(void) {}
#endif
void *_ZN3art7Runtime9instance_E;
void _ZN3art7Runtime20SetRuntimeDebugStateENS0_17RuntimeDebugStateE(void) {}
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
fixture() {
    local mode=$1
    shift
    "$cc" -shared -nostdlib "$@" build/outer.c -o build/outer.so
    "$tools/llvm-objcopy" --add-section .gnu_debugdata=build/mini.xz build/outer.so build/art-fixture.so
    build/art_symbols_test build/art-fixture.so "$mode"
}

xz --check=crc32 -c build/mini.so > build/mini.xz
fixture modern
fixture missing -DNO_COLLECTION
xz --check=crc64 -c build/mini.so > build/mini.xz
fixture legacy -DLEGACY -DNO_COLLECTION
fixture both -DLEGACY
