#pragma once

namespace client_patches {
// Leaves a match that is only waiting to start. Returns false if it's too early
bool leave_loading();
} // namespace client_patches
