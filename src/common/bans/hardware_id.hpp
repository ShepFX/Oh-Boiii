#pragma once

#include <utils/cryptography.hpp>

#include <optional>
#include <string>
#include <string_view>

// A scrambled ID for a player's PC that only means something to one server.
//
// The server offers its public key. The client mixes that key into the ID, so
// every server gets a different one, and encrypts the ID to the same key. A
// server that passes on another server's key gets an ID it can't read.
namespace bans::hardware_id {
// Many boards ship with the same made-up UUID. Banning one of those would ban
// strangers too
bool is_unique_board_uuid(std::string_view uuid);

std::string create_offer(const utils::cryptography::ecc::key &server_key);
// The server's public key, or an empty key if the data isn't an offer
utils::cryptography::ecc::key read_offer(std::string_view data);

// Slow on purpose, so that an ID can't be turned back into the serial it came
// from by trying them all
std::string derive(std::string_view machine,
                   const utils::cryptography::ecc::key &server_key);

std::string seal(std::string id,
                 const utils::cryptography::ecc::key &server_key);
// The ID in hex
std::optional<std::string> open(std::string sealed,
                                const utils::cryptography::ecc::key &key);
} // namespace bans::hardware_id
