#ifndef AGE_XOX_IMAGE_H
#define AGE_XOX_IMAGE_H

#include "age/xox_format.h"

struct age_xox_image_view {
    const struct age_xox_header *header;
    const struct age_xox_manifest *manifest;
    const struct age_xox_patch_record *patches;
    const struct age_xox_import_record *imports;
    const struct age_xox_relocation_record *relocations;
    const uint8_t *text;
    const uint8_t *rodata;
    const uint8_t *data;
    const uint8_t *signature;
};

struct age_core;

age_status_t age_xox_image_parse(const void *blob, size_t blob_size,
                                     struct age_xox_image_view *view_out);
age_status_t age_xox_image_authenticate(
    struct age_core *core,
    const void *blob,
    size_t blob_size,
    struct age_xox_image_view *view_out);

#endif
