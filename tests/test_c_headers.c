#include "brovideo/brovideo_c.h"

int brovideo_c_header_smoke(void) {
    return brovideo_version_major() == BROVIDEO_VERSION_MAJOR ? 0 : 1;
}
