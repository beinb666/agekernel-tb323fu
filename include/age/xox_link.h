#ifndef AGE_XOX_LINK_H
#define AGE_XOX_LINK_H

#include "age/xox_image.h"

struct age_xox_link_layout {
    void *text;
    void *rodata;
    void *data;
};

typedef age_status_t (*age_xox_symbol_resolver)(
    void *context,
    uint32_t symbol_kind,
    uint32_t symbol_index,
    uintptr_t *value_out);

age_status_t age_xox_apply_relocations(
    const struct age_xox_image_view *image,
    const struct age_xox_link_layout *layout,
    age_xox_symbol_resolver resolver,
    void *resolver_context);

#endif
