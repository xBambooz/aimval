#pragma once

#include <mutex>

namespace av {

// The client has one D3D11 immediate context. During asynchronous loading,
// serialize texture commands with each complete loading frame, including present.
inline std::mutex upload_context_mutex;

}
