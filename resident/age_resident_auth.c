#include "age/resident.h"
#include "monocypher-ed25519.h"

extern const uint8_t age_public_key_start[]
    __asm__("_binary_keys_age_ed25519_public_bin_start");
extern const uint8_t age_public_key_end[]
    __asm__("_binary_keys_age_ed25519_public_bin_end");

age_status_t age_resident_verify_xox(const void *signed_data,
                                         size_t signed_size,
                                         const void *signature,
                                         size_t signature_size,
                                         const struct age_identity *identity)
{
    size_t key_size = (size_t)(age_public_key_end - age_public_key_start);

    if (!signed_data || !signed_size || !signature || !identity ||
        signature_size != 64U || key_size != 32U)
        return AGE_EINVAL;
    return crypto_ed25519_check(signature, age_public_key_start,
                                signed_data, signed_size) == 0
        ? AGE_OK
        : AGE_EPERM;
}
