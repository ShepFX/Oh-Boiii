#include "hardware_id.hpp"

#include <utils/string.hpp>

#include <algorithm>
#include <array>

namespace bans::hardware_id {
namespace {
constexpr std::string_view OFFER_TAG = "HWID1";
constexpr std::string_view SALT_TAG = "oh-boiii-hardware-id-v1";
constexpr size_t ID_SIZE = 32;
constexpr int DERIVE_ROUNDS = 300'000;
} // namespace

bool is_unique_board_uuid(const std::string_view uuid) {
  if (uuid.size() != 16 || std::ranges::all_of(uuid, [&uuid](const char c) {
        return c == uuid[0];
      })) {
    return false;
  }

  const std::string hex =
      utils::string::to_lower(utils::string::dump_hex(uuid, ""));
  constexpr auto placeholders = std::to_array<std::string_view>({
      "03000200040005000006000700080009",
      "00020003000400050006000700080009",
      "000102030405060708090a0b0c0d0e0f",
      "0123456789abcdef0123456789abcdef",
      "12345678123456781234567812345678",
      "12345678123412341234123456789abc",
      "12345678123456789012345678901234",
      "fefefefefefefefefefefefefefefefe",
  });
  return std::ranges::find(placeholders, hex) == placeholders.end();
}

std::string create_offer(const utils::cryptography::ecc::key &server_key) {
  return std::string(OFFER_TAG) + server_key.get_public_key();
}

utils::cryptography::ecc::key read_offer(const std::string_view data) {
  utils::cryptography::ecc::key key{};
  if (data.starts_with(OFFER_TAG)) {
    key.set(std::string(data.substr(OFFER_TAG.size())));
  }
  return key;
}

std::string derive(const std::string_view machine,
                   const utils::cryptography::ecc::key &server_key) {
  return utils::cryptography::pbkdf2_sha256::compute(
      std::string(machine), std::string(SALT_TAG) + server_key.get_public_key(),
      DERIVE_ROUNDS, ID_SIZE);
}

std::string seal(std::string id,
                 const utils::cryptography::ecc::key &server_key) {
  if (id.size() != ID_SIZE ||
      !utils::cryptography::ecc::encrypt(server_key, id)) {
    return {};
  }
  return id;
}

std::optional<std::string> open(std::string sealed,
                                const utils::cryptography::ecc::key &key) {
  if (sealed.empty() || !utils::cryptography::ecc::decrypt(key, sealed) ||
      sealed.size() != ID_SIZE) {
    return std::nullopt;
  }
  return utils::string::to_lower(utils::string::dump_hex(sealed, ""));
}
} // namespace bans::hardware_id
