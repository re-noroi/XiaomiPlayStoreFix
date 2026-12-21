#pragma once

#include <elf.h>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <unordered_map>

// Names refer to the mapped file. The caller must keep it mapped for the lifetime of the index.
using SymbolIndex = std::unordered_map<std::string_view, uintptr_t>;

inline bool ReadArtSymbols(std::string_view file, uintptr_t bias, SymbolIndex &out) {
    auto contains = [&](uint64_t offset, uint64_t bytes) {
        return offset <= file.size() && bytes <= file.size() - offset;
    };
    Elf64_Ehdr header;
    if (file.size() < sizeof(header)) return false;
    std::memcpy(&header, file.data(), sizeof(header));
    if (std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 || header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_ident[EI_DATA] != ELFDATA2LSB || header.e_machine != EM_AARCH64 ||
        header.e_type != ET_DYN || header.e_ehsize != sizeof(header) ||
        header.e_shentsize != sizeof(Elf64_Shdr) ||
        !contains(header.e_shoff, header.e_shnum * sizeof(Elf64_Shdr))) return false;

    auto section = [&](size_t i) {
        Elf64_Shdr entry;
        std::memcpy(&entry, file.data() + header.e_shoff + i * sizeof(entry), sizeof(entry));
        return entry;
    };
    SymbolIndex symbols;
    for (size_t i = 0; i < header.e_shnum; ++i) {
        auto table = section(i);
        if (table.sh_type != SHT_SYMTAB && table.sh_type != SHT_DYNSYM) continue;
        if (table.sh_link >= header.e_shnum || table.sh_entsize != sizeof(Elf64_Sym) ||
            table.sh_size % sizeof(Elf64_Sym) || !contains(table.sh_offset, table.sh_size)) return false;
        auto strings = section(table.sh_link);
        if (strings.sh_type != SHT_STRTAB || !contains(strings.sh_offset, strings.sh_size)) return false;
        auto names = file.substr(strings.sh_offset, strings.sh_size);
        if (names.empty() || names.back() != '\0') return false;
        for (size_t pos = 0; pos < table.sh_size; pos += sizeof(Elf64_Sym)) {
            Elf64_Sym sym;
            std::memcpy(&sym, file.data() + table.sh_offset + pos, sizeof(sym));
            if (!sym.st_value || sym.st_shndx == SHN_UNDEF || !sym.st_name) continue;
            if (sym.st_name >= names.size() || sym.st_value > UINTPTR_MAX - bias) return false;
            if (sym.st_shndx >= SHN_LORESERVE) continue;
            if (sym.st_shndx >= header.e_shnum) return false;
            symbols.emplace(names.data() + sym.st_name, bias + sym.st_value);
        }
    }
    if (symbols.empty()) return false;
    out.swap(symbols);
    return true;
}
