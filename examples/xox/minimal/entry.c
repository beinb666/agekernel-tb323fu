#include "age/xox_format.h"

__attribute__((section(".text.entry")))
age_status_t age_xox_entry(
    const struct age_xox_runtime *runtime,
    age_module_id_t module_id,
    uint32_t event,
    const void *payload,
    size_t payload_size)
{
    (void)payload;
    (void)payload_size;
    if (!runtime || runtime->abi_version != AGE_XOX_ABI_VERSION ||
        !module_id)
        return AGE_EINVAL;
    /* START and every periodic tick refresh the watchdog; a module that only
     * heartbeats at START would be quarantined one timeout later. */
    if (event == AGE_XOX_START || event == AGE_XOX_TICK)
        return runtime->heartbeat(runtime->context, module_id);
    return AGE_OK;
}
