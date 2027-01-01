#include "runtime/metal_plugin/Navi3Dispatch.h"
#include <assert.h>

int main(void)
{
    assert(navi3_group_count(0, 8) == 0);
    assert(navi3_group_count(8, 0) == 0);
    assert(navi3_group_count(64, 32) == 2);
    assert(navi3_group_count(65, 32) == 3);
    assert(navi3_group_count(UINT32_MAX, 2) == 2147483648u);
    assert(navi3_group_count(UINT64_MAX, 2) == 0);
    assert(navi3_group_count(1, UINT64_MAX) == 0);
    return 0;
}
