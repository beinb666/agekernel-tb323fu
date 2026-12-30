#ifndef AGE_FIRMWARE_H
#define AGE_FIRMWARE_H

#include <stddef.h>
#include <stdint.h>

#define AGE_FIRMWARE_MAGIC 0x0000315746454741ULL
#define AGE_FIRMWARE_VERSION 1U
#define AGE_FIRMWARE_OUTER_SIZE 0x4000U
#define AGE_FIRMWARE_HEADER_SIZE 64U
#define AGE_FIRMWARE_PREFIX_SIZE 44U

#define AGE_FIRMWARE_MAGIC_OFFSET 0U
#define AGE_FIRMWARE_VERSION_OFFSET 8U
#define AGE_FIRMWARE_HEADER_SIZE_OFFSET 12U
#define AGE_FIRMWARE_TOTAL_SIZE_OFFSET 16U
#define AGE_FIRMWARE_INNER_SIZE_OFFSET 24U
#define AGE_FIRMWARE_INNER_SIZE_INVERSE_OFFSET 32U
#define AGE_FIRMWARE_INNER_CRC32C_OFFSET 40U
#define AGE_FIRMWARE_PREFIX_CRC32C_OFFSET 44U

/*
 * The inner shell starts on a 4 KiB boundary: its .text is one of the ranges
 * age_mmu_set_range() maps with page granularity, so a page-aligned base is a
 * hard requirement.  The gap between the manifest and the inner shell is
 * padding.
 */
#define AGE_FIRMWARE_INNER_OFFSET 0x5000U

/*
 * The kernel entry branch is redirected to AGE, so the word it replaced has to
 * travel with the image.  Both fields sit past AGE_FIRMWARE_PREFIX_SIZE, which
 * keeps the manifest prefix digest independent of the hook.
 */
#define AGE_FIRMWARE_KERNEL_HOOK_WORD_OFFSET 48U
#define AGE_FIRMWARE_KERNEL_HOOK_OFFSET_OFFSET 52U

static inline uint32_t age_crc32c_update(uint32_t crc,
                                           const void *data,
                                           size_t size)
{
    const uint8_t *bytes = data;

    while (size >= sizeof(uint64_t)) {
        uint64_t word = (uint64_t)bytes[0] |
                        ((uint64_t)bytes[1] << 8) |
                        ((uint64_t)bytes[2] << 16) |
                        ((uint64_t)bytes[3] << 24) |
                        ((uint64_t)bytes[4] << 32) |
                        ((uint64_t)bytes[5] << 40) |
                        ((uint64_t)bytes[6] << 48) |
                        ((uint64_t)bytes[7] << 56);

        __asm__ volatile("crc32cx %w0, %w0, %1"
                         : "+r"(crc)
                         : "r"(word));
        bytes += sizeof(word);
        size -= sizeof(word);
    }
    while (size-- > 0U) {
        uint32_t byte = *bytes++;

        __asm__ volatile("crc32cb %w0, %w0, %w1"
                         : "+r"(crc)
                         : "r"(byte));
    }
    return crc;
}

static inline uint32_t age_crc32c(const void *data, size_t size)
{
    return ~age_crc32c_update(UINT32_MAX, data, size);
}

#endif
