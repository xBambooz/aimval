#pragma once

#include_next <DirectXMath.h>

// Its sal.h defines these as nothing, and libstdc++ uses them as names.
#undef __null
#undef __pre
#undef __success
#undef __valid
