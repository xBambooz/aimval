file(SHA256 "${HELPER}" digest)
file(WRITE "quick_host_digest.hpp" "#pragma once\n#define AV_QUICK_HOST_SHA256 \"${digest}\"\n")
