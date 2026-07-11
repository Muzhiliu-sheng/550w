#include "moss_splash.h"
#include <cstring>
#include <cstdio>
#include <vector>

#include "esp_log.h"

namespace moss_splash {

#pragma pack(push, 1)
struct MmapHeader {
    char     magic[4];        // "MMAP"
    uint32_t version;
    uint32_t name_len;
    uint32_t files;
    uint32_t checksum;
    uint32_t payload_len;
    uint32_t reserved[2];
};
#pragma pack(pop)

bool find_asset_in_bin(const uint8_t* base, size_t size, const char* name, AssetInfo& out) {
    if (base == nullptr || name == nullptr) {
        return false;
    }
    if (size < 32) {
        return false;
    }
    if (std::memcmp(base, "MMAP", 4) != 0) {
        return false;
    }

    MmapHeader hdr;
    std::memcpy(&hdr, base, sizeof(MmapHeader));

    const uint32_t name_len = hdr.name_len;
    const uint32_t stride   = name_len + 12;
    const uint32_t table_len = hdr.files * stride;
    const uint32_t table_start = sizeof(MmapHeader);
    const uint32_t data_start  = table_start + table_len;

    if (data_start > size) {
        return false;
    }

    for (uint32_t i = 0; i < hdr.files; i++) {
        const uint8_t* entry = base + table_start + i * stride;
        const char* asset_name = (const char*)entry;
        if (std::strcmp(asset_name, name) == 0) {
            uint32_t payload_size = *(const uint32_t*)(entry + name_len);
            uint32_t offset       = *(const uint32_t*)(entry + name_len + 4);
            uint16_t w            = *(const uint16_t*)(entry + name_len + 8);
            uint16_t h            = *(const uint16_t*)(entry + name_len + 10);
            out.name = asset_name;
            // 跳过 0x5A5A ASSETS_FILE_MAGIC_HEAD (eaf_init 期望数据从 0x89EAF 开始)
            out.data = base + data_start + offset + 2;
            out.size = payload_size;
            out.width = w;
            out.height = h;
            return true;
        }
    }
    return false;
}

bool find_asset(const char* name, AssetInfo& out) {
    return find_asset_in_bin(emote_assets_bin, emote_assets_bin_size(), name, out);
}

}  // namespace moss_splash