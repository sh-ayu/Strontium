#include "Targets.hpp"
#include <android/log.h>
#include <link.h>
#include <memory>
namespace mobile {
uintptr_t address[Count]{};
static bool matches(const unsigned char *p, size_t length) {
    constexpr auto id = decode<20>(Build);
    while (length >= 12) {
        Elf64_Nhdr h;
        std::memcpy(&h, p, 12);
        p += 12;
        length -= 12;
        size_t n = (size_t(h.n_namesz) + 3) & ~size_t(3), d = (size_t(h.n_descsz) + 3) & ~size_t(3);
        if (n + d > length)
            return false;
        if (h.n_type == NT_GNU_BUILD_ID && h.n_namesz == 4 && h.n_descsz == id.size() && !std::memcmp(p, "GNU", 4))
            return !std::memcmp(p + n, id.data(), id.size());
        p += n + d;
        length -= n + d;
    }
    return false;
}
bool resolve() {
    auto scanner = std::make_unique<Scanner>();
    uintptr_t base = 0;
    struct Lookup {
        Scanner &scan;
        uintptr_t &base;
    } state{*scanner, base};
    dl_iterate_phdr(
        [](dl_phdr_info *info, size_t, void *data) {
            if (!info->dlpi_name || (std::string_view(info->dlpi_name) != "libminecraftpe.so" &&
                                     !std::string_view(info->dlpi_name).ends_with("/libminecraftpe.so")))
                return 0;
            auto &lookup = *static_cast<Lookup *>(data);
            auto each = [&](auto fn) {
                for (int i = 0; i < info->dlpi_phnum; ++i) {
                    auto &h = info->dlpi_phdr[i];
                    fn(h, reinterpret_cast<const unsigned char *>(info->dlpi_addr + h.p_vaddr));
                }
            };
            bool match = false;
            each([&](auto &h, auto p) {
                if (h.p_type == PT_NOTE)
                    match |= matches(p, h.p_filesz);
            });
            if (!match)
                return 1;
            lookup.base = info->dlpi_addr;
            each([&](auto &h, auto p) {
                if (h.p_type == PT_LOAD && (h.p_flags & PF_X)) {
                    if (!(h.p_flags & PF_R))
                        lookup.base = 0;
                    else
                        lookup.scan.scan(p, h.p_filesz, h.p_vaddr);
                }
            });
            // Runs after every segment was scanned, so a match elsewhere still rejects the target.
            each([&](auto &h, auto p) {
                if (h.p_type == PT_LOAD && (h.p_flags & PF_X) && (h.p_flags & PF_R))
                    lookup.scan.acceptDetoured(p, h.p_filesz, h.p_vaddr);
            });
            return 1;
        },
        &state);
    if (!base) {
        __android_log_print(ANDROID_LOG_ERROR, "Strontium", "Missing or incompatible Minecraft 1.26.71.1 build-id");
        return false;
    }
    bool ok = true;
    for (unsigned i = 0; i < Count; ++i) {
        if (scanner->valid(i)) {
            address[i] = base + targets[i].rva;
            if (scanner->detoured & (1u << i))
                __android_log_print(ANDROID_LOG_INFO, "Strontium", "%s is already hooked by another mod; chaining",
                                    targets[i].name);
        } else {
            address[i] = 0;
            __android_log_print(ANDROID_LOG_ERROR, "Strontium", "%s matches=%u, offset=%zx", targets[i].name,
                                scanner->hits[i], scanner->offsets[i]);
            if (targets[i].kind == Required)
                ok = false;
        }
    }
    return ok;
}
} // namespace mobile
