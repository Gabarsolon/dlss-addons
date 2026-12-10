// Included by core.cpp. Engine variables are records in the game's .data section:
//   +0x00 name pointer, +0x08 default text pointer, +0x10 description pointer, +0x18 type/flags,
//   and the current value as an int at -0x08 and a float at -0x04 from the record.
// A record is used only if the name, default text and layout match; otherwise nothing is written.
// Only these data values are written, never code. A game restart restores the engine's own value.
namespace cvar {

struct Variable {
    uint8_t *record = nullptr;
    bool is_float = false;
    bool valid() const { return record != nullptr; }
    float read() const { return is_float ? *reinterpret_cast<float *>(record - 4) : float(*reinterpret_cast<int *>(record - 8)); }
    void write(float value) const {
        if (!record) return;
        if (is_float) {
            *reinterpret_cast<float *>(record - 4) = value;
            *reinterpret_cast<int *>(record - 8) = int(value);
        } else {
            *reinterpret_cast<int *>(record - 8) = int(value);
            *reinterpret_cast<float *>(record - 4) = value;
        }
    }
};

inline bool section(const char *wanted, uint8_t *&begin, size_t &size) {
    auto *base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
    const auto *header = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        if (strncmp(reinterpret_cast<const char *>(header[i].Name), wanted, 8) == 0) {
            begin = base + header[i].VirtualAddress; size = header[i].Misc.VirtualSize; return true;
        }
    return false;
}

// type_mask checks the low 16 bits of the flags word at +0x18 (0x0c float, 0x0a int in this build).
inline Variable find(const char *name, const char *default_text, uint16_t type, bool as_float = false) {
    uint8_t *rdata, *data; size_t rdata_size, data_size;
    if (!section(".rdata", rdata, rdata_size) || !section(".data", data, data_size)) return {};
    const size_t length = strlen(name) + 1;
    uint8_t *text = nullptr;
    for (size_t i = 1; i + length <= rdata_size; ++i)
        if (rdata[i - 1] == 0 && memcmp(rdata + i, name, length) == 0) { text = rdata + i; break; }
    if (!text) return {};
    for (size_t i = 16; i + 0x20 <= data_size; i += 8) {
        auto *record = data + i;
        if (*reinterpret_cast<uint8_t **>(record) != text) continue;
        const auto *fallback = *reinterpret_cast<const char **>(record + 8);
        const auto flags = *reinterpret_cast<const uint32_t *>(record + 0x18);
        if (!fallback || reinterpret_cast<uint8_t *>(const_cast<char *>(fallback)) < rdata ||
            reinterpret_cast<const uint8_t *>(fallback) >= rdata + rdata_size || strcmp(fallback, default_text) != 0 ||
            (flags & 0xffff) != type) continue;
        return { record, type == 0x0c || as_float };
    }
    return {};
}
}
