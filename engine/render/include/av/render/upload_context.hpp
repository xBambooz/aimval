#pragma once

#include <mutex>

namespace av {

// The client has one D3D11 immediate context. During asynchronous loading,
// serialize texture commands with each complete loading or menu frame, including present.
// Recursive because a menu frame can upload its own textures.
inline std::recursive_mutex upload_context_mutex;

}
