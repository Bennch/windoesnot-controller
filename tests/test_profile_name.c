#include <assert.h>
#include "../dstx/src/profile_name.h"

int main(void) {
    assert(dstx_profile_name_valid("Default"));
    assert(dstx_profile_name_valid("Mein Profil"));
    assert(!dstx_profile_name_valid(""));
    assert(!dstx_profile_name_valid("."));
    assert(!dstx_profile_name_valid(".."));
    assert(!dstx_profile_name_valid("../../outside"));
    assert(!dstx_profile_name_valid("folder\\name"));
    assert(!dstx_profile_name_valid("bad\nname"));
    return 0;
}
