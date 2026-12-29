#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace fastdl {
// An IPv4 address with its first number in the highest byte
using ipv4_address = uint32_t;

constexpr ipv4_address make_ipv4(const uint8_t a, const uint8_t b,
                                 const uint8_t c, const uint8_t d) {
  return static_cast<uint32_t>(a) << 24 | static_cast<uint32_t>(b) << 16 |
         static_cast<uint32_t>(c) << 8 | d;
}

struct ipv4_block {
  ipv4_address start{};
  int prefix_length{};

  constexpr bool contains(const ipv4_address address) const {
    return (address ^ this->start) >> (32 - this->prefix_length) == 0;
  }
};

constexpr ipv4_block THIS_PC{make_ipv4(127, 0, 0, 0), 8};

// Everything that isn't on the internet
constexpr std::array LOCAL_BLOCKS{
    THIS_PC,
    // Also reaches this PC on some systems
    ipv4_block{make_ipv4(0, 0, 0, 0), 8},
    // Home and company networks
    ipv4_block{make_ipv4(10, 0, 0, 0), 8},
    ipv4_block{make_ipv4(172, 16, 0, 0), 12},
    ipv4_block{make_ipv4(192, 168, 0, 0), 16},
    ipv4_block{make_ipv4(169, 254, 0, 0), 16},
    // Between a provider and its customers, and VPNs such as Tailscale
    ipv4_block{make_ipv4(100, 64, 0, 0), 10},
    ipv4_block{make_ipv4(192, 0, 0, 0), 24},
    // Multicast, reserved and broadcast
    ipv4_block{make_ipv4(224, 0, 0, 0), 3},
};

// A server picks the addresses its files come from. It may not point the
// player's PC at the player's own network, unless it's in there itself.
constexpr bool may_download_from(const ipv4_address address,
                                 const std::optional<ipv4_address> server) {
  if (address == server) {
    return true;
  }
  const auto block =
      std::ranges::find_if(LOCAL_BLOCKS, [address](const ipv4_block &entry) {
        return entry.contains(address);
      });
  if (block == LOCAL_BLOCKS.end()) {
    return true;
  }
  return server && (THIS_PC.contains(*server) || block->contains(*server));
}
} // namespace fastdl
