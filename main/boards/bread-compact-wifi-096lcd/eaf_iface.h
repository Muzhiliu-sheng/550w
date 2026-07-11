#pragma once

// EAF decoder 最小兼容子集
// 这里只声明我们用到的 eaf_init / eaf_deinit / eaf_frame_decode 等符号,
// 因为 gfx_eaf_dec.h 是 esp_emote_gfx 的 PRIVA TE 头, 外部组件不可访问.
// 实际实现由 esp_emote_gfx 组件提供, 我们在链接时使用.

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EAF_MAGIC_HEAD      0x5A5A
#define EAF_MAGIC_LEN       2
#define EAF_FORMAT_MAGIC    0x89
#define EAF_FORMAT_STR      "EAF"
#define AAF_FORMAT_STR      "AAF"

#define EAF_FORMAT_OFFSET   0
#define EAF_STR_OFFSET      1
#define EAF_NUM_OFFSET      4
#define EAF_CHECKSUM_OFFSET 8
#define EAF_TABLE_LEN       12
#define EAF_TABLE_OFFSET    16

#pragma pack(1)
typedef struct {
    uint32_t frame_size;
    uint32_t frame_offset;
} eaf_frame_table_entry_t;
#pragma pack()

typedef struct {
    char    format[3];
    char    version[6];
    uint8_t bit_depth;
    uint16_t width;
    uint16_t height;
    uint16_t blocks;
    uint16_t block_height;
    uint32_t *block_len;
    uint16_t data_offset;
    uint8_t  *palette;
    int      num_colors;
} eaf_header_t;

typedef enum {
    EAF_FORMAT_VALID   = 0,
    EAF_FORMAT_REDIRECT = 1,
    EAF_FORMAT_INVALID = 2,
    EAF_FORMAT_FLAG    = 3
} eaf_format_type_t;

typedef void* eaf_format_handle_t;

esp_err_t eaf_init(const uint8_t* data, size_t data_len, eaf_format_handle_t* ret_parser);
esp_err_t eaf_deinit(eaf_format_handle_t handle);
int        eaf_get_total_frames(eaf_format_handle_t handle);
eaf_format_type_t eaf_get_frame_info(eaf_format_handle_t handle, int frame_index, eaf_header_t* frame_info);
void       eaf_free_header(eaf_header_t* header);
esp_err_t  eaf_frame_decode(eaf_format_handle_t handle, int frame_index,
                            uint8_t* frame_buffer, size_t frame_buffer_size,
                            bool swap_bytes);

#ifdef __cplusplus
}
#endif
