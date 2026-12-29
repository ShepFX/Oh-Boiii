#pragma once

#include <cstdint>
#include <string>

#include <utils/cryptography.hpp>

// A player's ID is made from their key, so signing with that key proves who
// they are. A party's host checks this before giving a friend its address.
namespace party_proof {
struct proof {
  std::string public_key; // Both in hex
  std::string signature;
};

// nonce is the one the host is using for its open party right now, so a proof
// is no use to another host, or once the party has closed
proof create(const utils::cryptography::ecc::key &key, uint64_t host_id,
             const std::string &nonce);
bool verify(const proof &proof, uint64_t player_id, uint64_t host_id,
            const std::string &nonce);

// Shows a list server that our ID is ours. The server ties the challenge to our
// address, so it can't be used from anywhere else
proof create_for_list(const utils::cryptography::ecc::key &key,
                      const std::string &challenge);
} // namespace party_proof
