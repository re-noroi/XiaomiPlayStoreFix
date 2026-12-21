#include "../native/art_symbols.hpp"

#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main(int argc, char **argv) {
    assert(argc == 2);
    std::ifstream input(argv[1], std::ios::binary);
    std::string file(std::istreambuf_iterator<char>(input), {});
    constexpr uintptr_t bias = 0x10000000;
    constexpr auto shorty = "_ZN3artL15GetMethodShortyEP7_JNIEnvP10_jmethodID";
    constexpr auto visible = "_ZN3art11ClassLinker26VisiblyInitializedCallback22MarkVisiblyInitializedEPNS_6ThreadE";
    ArtSymbols art;
    assert(art.Load(file, bias));
    assert(art.HasMiniDebugInfo());
    if (auto missing = art.MissingClassLinkerGroup()) {
        std::cerr << "Missing: " << missing << '\n';
        return 1;
    }
    for (auto name : {shorty, visible, "art_quick_to_interpreter_bridge", "art_quick_generic_jni_trampoline"}) {
        auto address = reinterpret_cast<uintptr_t>(art.Find(name));
        assert(address > bias);
        std::cout << name << " resolved at ELF offset " << std::hex << address - bias << '\n';
    }

    SymbolIndex ordinary;
    std::string_view compressed;
    assert(ReadArtSymbols(file, bias, ordinary, &compressed));
    assert(!compressed.empty());
    for (auto [name, address] : ordinary)
        assert(reinterpret_cast<uintptr_t>(art.Find(name)) == address);

    // A corrupt XZ stream must not expose stale symbols or invalidate ordinary lookups.
    file[compressed.data() - file.data()] = 0;
    assert(art.Load(file, bias));
    assert(!art.HasMiniDebugInfo());
    assert(!art.Find(shorty));
    assert(art.MissingClassLinkerGroup());
    for (auto [name, address] : ordinary)
        assert(reinterpret_cast<uintptr_t>(art.Find(name)) == address);
}
