#include "pe.h"

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace exeki::pe {
namespace {

uint32_t align_down(uint32_t value, uint32_t alignment) {
    return alignment ? value / alignment * alignment : value;
}

}  // namespace

bool file_offset(const Image& image, uint32_t rva, uint32_t size, uint32_t& offset) {
    if (size == 0) {
        offset = 0;
        return true;
    }
    if (rva < image.size_of_headers && uint64_t(rva) + size <= image.bytes.size()) {
        offset = rva;
        return true;
    }
    for (const Section& section : image.sections) {
        const uint32_t span = std::max(section.virtual_size, section.raw_size);
        if (rva >= section.virtual_address && rva - section.virtual_address < span) {
            const uint32_t delta = rva - section.virtual_address;
            if (delta >= section.raw_size) return false;
            const uint64_t file_position = uint64_t(section.raw_offset) + delta;
            if (file_position + size > image.bytes.size()) return false;
            if (delta + size > section.raw_size) return false;
            offset = static_cast<uint32_t>(file_position);
            return true;
        }
    }
    return false;
}

bool load(const std::wstring& path, Image& image, std::string& error) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "Could not open payload DLL.";
        return false;
    }
    image = {};
    image.bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    if (image.bytes.size() < sizeof(IMAGE_DOS_HEADER)) {
        error = "Payload DLL is too small.";
        return false;
    }

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.bytes.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        error = "Payload DLL does not have a valid DOS header.";
        return false;
    }
    const uint32_t nt_offset = static_cast<uint32_t>(dos->e_lfanew);
    if (nt_offset > image.bytes.size() || image.bytes.size() - nt_offset < sizeof(IMAGE_NT_HEADERS64)) {
        error = "Payload DLL has an invalid NT header offset.";
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.bytes.data() + nt_offset);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        error = "Payload DLL is not a 64-bit PE image.";
        return false;
    }
    if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) {
        error = "Payload DLL is not x64.";
        return false;
    }
    if (nt->FileHeader.NumberOfSections == 0 || nt->FileHeader.NumberOfSections > 96) {
        error = "Payload DLL has an invalid section count.";
        return false;
    }

    const auto& optional = nt->OptionalHeader;
    image.preferred_base = optional.ImageBase;
    image.entry_rva = optional.AddressOfEntryPoint;
    image.size_of_image = optional.SizeOfImage;
    image.size_of_headers = std::min<uint32_t>(optional.SizeOfHeaders, static_cast<uint32_t>(image.bytes.size()));
    image.section_alignment = optional.SectionAlignment;
    image.file_alignment = optional.FileAlignment;

    if (optional.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_BASERELOC) {
        image.reloc_rva = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress;
        image.reloc_size = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].Size;
    }
    if (optional.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT) {
        image.import_rva = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        image.import_size = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size;
    }
    if (optional.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_EXPORT) {
        image.export_rva = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
        image.export_size = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size;
    }

    const auto* section_table = IMAGE_FIRST_SECTION(nt);
    image.sections.reserve(nt->FileHeader.NumberOfSections);
    for (uint32_t index = 0; index < nt->FileHeader.NumberOfSections; ++index) {
        const IMAGE_SECTION_HEADER& raw = section_table[index];
        Section section;
        const char* name = reinterpret_cast<const char*>(raw.Name);
        section.name.assign(name, strnlen(name, IMAGE_SIZEOF_SHORT_NAME));
        section.virtual_address = raw.VirtualAddress;
        section.virtual_size = raw.Misc.VirtualSize;
        section.raw_offset = raw.PointerToRawData;
        section.raw_size = raw.SizeOfRawData;
        section.characteristics = raw.Characteristics;
        if (section.raw_offset > image.bytes.size() || section.raw_size > image.bytes.size() - section.raw_offset) {
            error = "Payload DLL has a section outside the file.";
            return false;
        }
        image.sections.push_back(std::move(section));
    }

    if (optional.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG) {
        const uint32_t lc_rva = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG].VirtualAddress;
        const auto* lc = at<IMAGE_LOAD_CONFIG_DIRECTORY64>(image, lc_rva);
        if (lc && lc->SecurityCookie >= image.preferred_base) {
            image.security_cookie_rva = static_cast<uint32_t>(lc->SecurityCookie - image.preferred_base);
        }
    }

    if (optional.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_TLS) {
        const uint32_t tls_rva = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS].VirtualAddress;
        if (tls_rva) {
            const auto* tls = at<IMAGE_TLS_DIRECTORY64>(image, tls_rva);
            if (tls && tls->AddressOfIndex >= image.preferred_base) {
                const uint64_t raw_start = tls->StartAddressOfRawData - image.preferred_base;
                const uint64_t raw_end = tls->EndAddressOfRawData - image.preferred_base;
                if (raw_end >= raw_start && raw_end - raw_start <= 1024 * 1024 &&
                    tls->AddressOfIndex - image.preferred_base <= image.size_of_image) {
                    image.tls.present = true;
                    image.tls.index_rva = static_cast<uint32_t>(tls->AddressOfIndex - image.preferred_base);
                    image.tls.raw_start_rva = static_cast<uint32_t>(raw_start);
                    image.tls.raw_end_rva = static_cast<uint32_t>(raw_end);
                    image.tls.zero_fill = tls->SizeOfZeroFill;
                    image.tls.callbacks_rva = tls->AddressOfCallBacks >= image.preferred_base
                        ? static_cast<uint32_t>(tls->AddressOfCallBacks - image.preferred_base)
                        : 0;
                }
            }
        }
    }

    if (image.entry_rva == 0 || image.size_of_image == 0) {
        error = "Payload DLL has no entry point.";
        return false;
    }
    return true;
}

uint32_t export_rva(const Image& image, const std::string& name) {
    if (!image.export_rva) return 0;
    const auto* directory = at<IMAGE_EXPORT_DIRECTORY>(image, image.export_rva);
    if (!directory || !directory->NumberOfNames || !directory->NumberOfFunctions) return 0;

    const uint32_t name_count = std::min<uint32_t>(directory->NumberOfNames, 65536);
    const uint32_t function_count = std::min<uint32_t>(directory->NumberOfFunctions, 65536);

    const auto* names = at<uint32_t>(image, directory->AddressOfNames);
    const auto* ordinals = at<uint16_t>(image, directory->AddressOfNameOrdinals);
    const auto* functions = at<uint32_t>(image, directory->AddressOfFunctions);
    if (!names || !ordinals || !functions) return 0;

    for (uint32_t index = 0; index < name_count; ++index) {
        uint32_t name_offset = 0;
        if (!file_offset(image, names[index], 1, name_offset)) continue;
        const char* candidate = reinterpret_cast<const char*>(image.bytes.data() + name_offset);
        const size_t available = image.bytes.size() - name_offset;
        const size_t length = strnlen(candidate, std::min<size_t>(available, 512));
        if (length != name.size() || memcmp(candidate, name.data(), length) != 0) continue;

        const uint16_t ordinal = ordinals[index];
        if (ordinal >= function_count) return 0;
        const uint32_t function_rva = functions[ordinal];
        if (function_rva >= image.export_rva && function_rva < image.export_rva + image.export_size) {
            return 0;  // Forwarded export; the payload does not use one for its bootstrap.
        }
        return function_rva;
    }
    return 0;
}

uint32_t section_protection(uint32_t characteristics) {
    const bool execute = (characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
    const bool read = (characteristics & IMAGE_SCN_MEM_READ) != 0;
    const bool write = (characteristics & IMAGE_SCN_MEM_WRITE) != 0;
    const bool uninitialized = (characteristics & IMAGE_SCN_CNT_UNINITIALIZED_DATA) != 0;
    if (write || uninitialized) return execute ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    if (execute && read) return PAGE_EXECUTE_READ;
    if (execute) return PAGE_EXECUTE;
    if (read) return PAGE_READONLY;
    return PAGE_READONLY;
}

}  // namespace exeki::pe
