#include "age_internal.h"
#include "age/xox_image.h"

age_status_t age_xox_image_authenticate(
    struct age_core *core,
    const void *blob,
    size_t blob_size,
    struct age_xox_image_view *view_out)
{
    struct age_xox_image_view view;
    age_status_t status;

    if (!core || !blob || !view_out)
        return AGE_EINVAL;
    status = age_xox_image_parse(blob, blob_size, &view);
    if (status != AGE_OK)
        return status;
    /*
     * 签名是可选的：镜像里没有签名区就直接接受，方便直接分发模块。
     * 只有当镜像带了签名、且宿主声明具备校验能力时才真正验签；
     * 验签失败仍按失败处理，不会“有签名就跳过”。
     */
    if (view.header->signature_size &&
        (core->host.capabilities & AGE_HOST_CAP_XOX_VERIFY) &&
        core->host.verify_xox_image) {
        status = core->host.verify_xox_image(
            core->host.context, blob, (size_t)view.header->signature_offset,
            view.signature, view.header->signature_size,
            &view.manifest->identity);
        if (status != AGE_OK)
            return status;
    }
    age_memcpy(view_out, &view, sizeof(*view_out));
    return AGE_OK;
}
