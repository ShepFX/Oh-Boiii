#include "party_proof.hpp"

#include <charconv>
#include <format>
#include <optional>

namespace party_proof {
namespace {
constexpr size_t MAX_HEX_LENGTH = 400;

std::string to_hex(const std::string &data) {
  std::string result;
  result.reserve(data.size() * 2);
  for (const char c : data)
    result += std::format("{:02x}", static_cast<uint8_t>(c));
  return result;
}

std::optional<std::string> from_hex(const std::string &text) {
  if (text.empty() || text.size() > MAX_HEX_LENGTH || text.size() % 2 != 0)
    return std::nullopt;
  std::string result;
  result.reserve(text.size() / 2);
  for (size_t i = 0; i < text.size(); i += 2) {
    uint8_t byte{};
    const char *end = text.data() + i + 2;
    const auto [parsed, error] =
        std::from_chars(text.data() + i, end, byte, 16);
    if (error != std::errc{} || parsed != end)
      return std::nullopt;
    result += static_cast<char>(byte);
  }
  return result;
}

// Game servers get players to sign 32 bytes of their choosing with the same
// key. This is always longer, so they can't ask for one of these.
std::string message(const uint64_t player_id, const uint64_t host_id,
                    const std::string &nonce) {
  return std::format("Oh-Boiii: let me join your open party\n{}\n{}\n{}",
                     player_id, host_id, nonce);
}

proof sign(const utils::cryptography::ecc::key &key, const std::string &text) {
  return {to_hex(key.get_public_key()),
          to_hex(utils::cryptography::ecc::sign_message(key, text))};
}
} // namespace

proof create(const utils::cryptography::ecc::key &key, const uint64_t host_id,
             const std::string &nonce) {
  return sign(key, message(key.get_hash(), host_id, nonce));
}

proof create_for_list(const utils::cryptography::ecc::key &key,
                      const std::string &challenge) {
  return sign(key, std::format("Oh-Boiii: this player ID is mine\n{}\n{}",
                               key.get_hash(), challenge));
}

bool verify(const proof &proof, const uint64_t player_id,
            const uint64_t host_id, const std::string &nonce) {
  const std::optional<std::string> public_key = from_hex(proof.public_key);
  const std::optional<std::string> signature = from_hex(proof.signature);
  if (!public_key || !signature)
    return false;

  utils::cryptography::ecc::key key{};
  key.set(*public_key);
  return key.is_valid() && key.get_hash() == player_id &&
         utils::cryptography::ecc::verify_message(
             key, message(player_id, host_id, nonce), *signature);
}
} // namespace party_proof
