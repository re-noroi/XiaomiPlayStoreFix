#pragma once

#include "elf_symbols.hpp"
#include "third_party/xz/xz.h"

#include <cstdlib>
#include <memory>

class ArtSymbols {
public:
    // The outer file stays mapped by the caller. MiniDebugInfo has its own backing store.
    bool Load(std::string_view file, uintptr_t bias) {
        std::string_view compressed;
        if (!ReadArtSymbols(file, bias, symbols_, &compressed)) return false;
        debug_.reset();
        if (!compressed.empty()) {
            SymbolIndex extra;
            auto decoded = Decode(compressed);
            if (!decoded.empty() && ReadArtSymbols(decoded, bias, extra)) {
                symbols_.merge(extra);  // Original definitions take precedence.
            } else {
                debug_.reset();
            }
        }
        return !symbols_.empty();
    }

    bool HasMiniDebugInfo() const { return debug_ != nullptr; }

    void *Find(std::string_view name) const {
        auto it = symbols_.find(name);
        if (it != symbols_.end()) return reinterpret_cast<void *>(it->second);

        // Clang can append .__uniq.<decimal> to internal ART functions. Never
        // substitute an overload, a compiler clone, or an ambiguous local symbol.
        if (!name.starts_with("_ZN3artL")) return nullptr;
        uintptr_t match = 0;
        for (const auto &[symbol, addr] : symbols_) {
            if (!symbol.starts_with(name)) continue;
            auto suffix = symbol.substr(name.size());
            if (!suffix.starts_with(".__uniq.")) continue;
            suffix.remove_prefix(8);
            if (suffix.empty() || suffix.find_first_not_of("0123456789") != suffix.npos) continue;
            if (match && match != addr) return nullptr;
            match = addr;
        }
        return reinterpret_cast<void *>(match);
    }

    void *FindPrefix(std::string_view prefix) const {
        for (const auto &[name, addr] : symbols_) {
            if (name.starts_with(prefix)) return reinterpret_cast<void *>(addr);
        }
        return nullptr;
    }

    // These groups are mandatory in LSPlant 6.4 ClassLinker::Init. The visibility
    // callback is optional, so absence of both spellings must not reject a ROM.
    const char *MissingClassLinkerGroup() const {
        if (!Find("_ZN3art11ClassLinker22FixupStaticTrampolinesEPNS_6ThreadENS_6ObjPtrINS_6mirror5ClassEEE") &&
            !Find("_ZN3art11ClassLinker22FixupStaticTrampolinesENS_6ObjPtrINS_6mirror5ClassEEE") &&
            !Find("_ZN3art11ClassLinker22FixupStaticTrampolinesEPNS_6mirror5ClassE"))
            return "FixupStaticTrampolines";
        if (!Find("_ZN3art11ClassLinker14RegisterNativeEPNS_6ThreadEPNS_9ArtMethodEPKv") &&
            !Find("_ZN3art9ArtMethod14RegisterNativeEPKv") &&
            !Find("_ZN3art9ArtMethod14RegisterNativeEPKvb") &&
            !Find("_ZN3art6mirror9ArtMethod14RegisterNativeEPNS_6ThreadEPKvb"))
            return "RegisterNative";
        if (!Find("_ZN3art11ClassLinker16UnregisterNativeEPNS_6ThreadEPNS_9ArtMethodE") &&
            !Find("_ZN3art9ArtMethod16UnregisterNativeEv") &&
            !Find("_ZN3art6mirror9ArtMethod16UnregisterNativeEPNS_6ThreadE"))
            return "UnregisterNative";
        if (!Find("_ZNK3art11ClassLinker27SetEntryPointsToInterpreterEPNS_9ArtMethodE") &&
            !(Find("art_quick_to_interpreter_bridge") && Find("art_quick_generic_jni_trampoline")))
            return "interpreter entry points";
        return nullptr;
    }

private:
    std::string_view Decode(std::string_view data) {
        // Single-call mode uses the output buffer as its dictionary, independent
        // of the dictionary size in the XZ header. Never retry with a larger buffer.
        constexpr size_t limit = 8 * 1024 * 1024;
        if (data.size() > limit) return {};
        static const bool initialized = [] {
            xz_crc32_init();
            xz_crc64_init();
            return true;
        }();
        (void)initialized;
        debug_.reset(static_cast<uint8_t *>(std::malloc(limit)));
        if (!debug_) return {};
        auto *decoder = xz_dec_init(XZ_SINGLE, 0);
        if (!decoder) return {};
        xz_buf buf{reinterpret_cast<const uint8_t *>(data.data()), 0, data.size(), debug_.get(), 0, limit};
        auto result = xz_dec_run(decoder, &buf);
        xz_dec_end(decoder);
        if (result != XZ_STREAM_END || buf.in_pos != data.size() || !buf.out_pos) return {};
        if (auto *smaller = std::realloc(debug_.get(), buf.out_pos)) {
            debug_.release();
            debug_.reset(static_cast<uint8_t *>(smaller));
        }
        return {reinterpret_cast<const char *>(debug_.get()), buf.out_pos};
    }

    std::unique_ptr<uint8_t, decltype(&std::free)> debug_{nullptr, std::free};
    SymbolIndex symbols_;
};
