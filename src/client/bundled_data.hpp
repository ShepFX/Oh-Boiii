#pragma once

#include <string>

namespace bundled_data {
// Writes the data files built into the exe to the data folder. Does nothing
// when they're already there.
void install();

// Whether a file is exactly the one built into the exe. The name is relative to
// the data folder, with forward slashes
bool is_original(const std::string &name, const std::string &data);
} // namespace bundled_data
