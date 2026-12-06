#include "version.h"

#ifndef VERSION_STRING
#define VERSION_STRING "v1.0.0"
#endif
#ifndef BUILD_COMMIT
#define BUILD_COMMIT "dev"
#endif
#ifndef EDITION_STRING
#define EDITION_STRING "CW"
#endif

const char Version[]     = "K1-CW " VERSION_STRING;
const char BuildCommit[] = BUILD_COMMIT;
const char Edition[]     = EDITION_STRING;
