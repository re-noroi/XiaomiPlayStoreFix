#include "../native/elf_symbols.hpp"

#include <cassert>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>

int main() {
    std::ifstream input("native/third_party/liblsplant.so", std::ios::binary);
    const std::string file(std::istreambuf_iterator<char>(input), {});
    SymbolIndex index;
    assert(ReadArtSymbols(file, 0, index));
    assert(index.contains("_ZN7lsplant2v24InitEP7_JNIEnvRKNS0_8InitInfoE"));
    auto reject = [](std::string_view bytes) {
        SymbolIndex result;
        assert(!ReadArtSymbols(bytes, 0, result));
        assert(result.empty());
    };
    reject({});
    reject(std::string_view(file).substr(0, sizeof(Elf64_Ehdr)));
    Elf64_Ehdr header;
    std::memcpy(&header, file.data(), sizeof(header));
    std::string bad = file;
    auto offset = UINT64_MAX;
    std::memcpy(bad.data() + offsetof(Elf64_Ehdr, e_shoff), &offset, sizeof(offset));
    reject(bad);
    for (size_t i = 0; i < header.e_shnum; ++i) {
        size_t pos = header.e_shoff + i * sizeof(Elf64_Shdr);
        Elf64_Shdr table;
        std::memcpy(&table, file.data() + pos, sizeof(table));
        if (table.sh_type != SHT_DYNSYM) continue;
        bad = file;
        table.sh_link = header.e_shnum;
        std::memcpy(bad.data() + pos, &table, sizeof(table));
        reject(bad);
        bad = file;
        for (size_t j = 0; j < table.sh_size; j += sizeof(Elf64_Sym)) {
            uint32_t name = UINT32_MAX;
            std::memcpy(bad.data() + table.sh_offset + j + offsetof(Elf64_Sym, st_name),
                        &name, sizeof(name));
        }
        reject(bad);
        return 0;
    }
    return 1;
}
