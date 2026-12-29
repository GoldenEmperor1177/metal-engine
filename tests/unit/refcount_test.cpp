#include "check.h"
#include "core/refcount.h"
#include "tests.h"

void test_refcount() {
    me::RefCount rc;
    CHECK(rc.value() == 1);
    CHECK(rc.add() == 2);
    CHECK(rc.add() == 3);
    CHECK(rc.release() == 2);
    CHECK(rc.release() == 1);
    CHECK(rc.release() == 0);
}
