#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace exeki::pe {

struct Section {
    std::string name;
    uint32_t virtual_address = 0;
    uint32_t virtual_size = 0;
    uint32_t raw_offset = 0;
    uint32_t raw_size = 0;
    uint32_t characteristics = 0;
};

struct TlsInfo {
    bool present = false;
    uint32_t index_rva = 0;
    uint32_t raw_start_rva = 0;
    uint32_t raw_end_rva = 0;
    uint32_t zero_fill = 0;
    uint32_t callbacks_rva = 0;
};

struct Image {
    std::vector<uint8_t> bytes;
    uint64_t preferred_base = 0;
    uint32_t entry_rva = 0;
    uint32_t size_of_image = 0;
    uint32_t size_of_headers = 0;
    uint32_t reloc_rva = 0;
    uint32_t reloc_size = 0;
    uint32_t security_cookie_rva = 0;
    uint32_t import_rva = 0;
    uint32_t import_size = 0;
    uint32_t export_rva = 0;
    uint32_t export_size = 0;
    uint32_t section_alignment = 0;
    uint32_t file_alignment = 0;
    std::vector<Section> sections;
    TlsInfo tls;
};

bool load(const std::wstring& path, Image& image, std::string& error);
uint32_t export_rva(const Image& image, const std::string& name);
uint32_t section_protection(uint32_t characteristics);

// Converts an RVA to an offset into Image::bytes. Returns false for ranges
// that are not backed by file data.
bool file_offset(const Image& image, uint32_t rva, uint32_t size, uint32_t& offset);

template <typename T>
const T* at(const Image& image, uint32_t rva) {
    uint32_t offset = 0;
    if (!file_offset(image, rva, static_cast<uint32_t>(sizeof(T)), offset)) return nullptr;
    return reinterpret_cast<const T*>(image.bytes.data() + offset);
}

}  // namespace exeki::pe
