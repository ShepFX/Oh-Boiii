#include "info_string.hpp"
#include "string.hpp"
#include <macros/macros.hpp>

namespace utils {
void info_string::parse(std::string buffer) {
  if (buffer[0] == '\\') {
    buffer = buffer.substr(1);
  }

  const std::vector<std::string> key_values = string::split(buffer, '\\');
  for (size_t i = 0; !key_values.empty() && i < (key_values.size() - 1);
       i += 2) {
    const auto &key = key_values[i];
    const auto &value = key_values[i + 1];

    if (!this->key_value_pairs_.contains(key)) {
      this->key_value_pairs_[key] = value;
    }
  }
}

std::string info_string::build() const {
  std::string info_string;
  for (const auto &[key, val] : this->key_value_pairs_) {
    info_string.append("\\");
    info_string.append(key);
    info_string.append("\\");
    info_string.append(val);
  }

  return info_string;
}

std::optional<std::string> info_string::find_only(std::string_view buffer,
                                                  const std::string_view key) {
  // Longer ones are cut or refused by the game
  constexpr size_t MAX_LENGTH = 1024;
  if (!buffer.starts_with('\\') || buffer.size() >= MAX_LENGTH) {
    return std::nullopt;
  }
  buffer.remove_prefix(1);

  const std::vector<std::string_view> parts =
      string::split(buffer, std::string_view("\\"));
  if (parts.size() % 2 != 0) {
    return std::nullopt;
  }

  const std::string wanted = string::to_lower(std::string(key));
  std::optional<std::string> value{};
  for (size_t i = 0; i < parts.size(); i += 2) {
    if (string::to_lower(std::string(parts[i])) != wanted) {
      continue;
    }
    if (value) {
      return std::nullopt;
    }
    value = std::string(parts[i + 1]);
  }
  return value;
}
} // namespace utils
