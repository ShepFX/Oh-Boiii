#include <std_include.hpp>

#include "lobby_server.hpp"

#include "../keys.hpp"
#include "../services.hpp"

#include <utils/cryptography.hpp>
#include <utils/string.hpp>

namespace demonware {
lobby_server::lobby_server(std::string name) : tcp_server(std::move(name)) {
  this->register_service<bdAnticheat>();
  this->register_service<bdBandwidthTest>();
  this->register_service<bdContentStreaming>();
  this->register_service<bdCounter>();
  this->register_service<bdDML>();
  this->register_service<bdEventLog>();
  this->register_service<bdGroup>();
  this->register_service<bdTags>();
  this->register_service<bdTeams>();
  this->register_service<bdStats>();
  this->register_service<bdStats2>();
  this->register_service<bdStats3>();
  this->register_service<bdStorage>();
  this->register_service<bdTitleUtilities>();
  this->register_service<bdObjectStore>();
  this->register_service<bdProfiles>();
  this->register_service<bdRichPresence>();
  this->register_service<bdFacebook>();
  this->register_service<bdUNK63>();
  this->register_service<bdUNK<55>>();
  this->register_service<bdPooledStorage>();
  this->register_service<bdUserGroups>();
  this->register_service<bdMarketplace>();
  this->register_service<bdLeague>();
  this->register_service<bdLeague2>();
  this->register_service<bdPublisherVariables>();
  this->register_service<bdDDL>();
  this->register_service<bdPresence>();
  this->register_service<bdMarketingComms>();
  this->register_service<bdMatchMaking>();
  this->register_service<bdReward>();
};

void lobby_server::send_reply(reply *data) {
  if (!data)
    return;
  this->send(data->data());
}

void lobby_server::handle(const std::string &packet) {
  constexpr int32_t client_header_size = 0xC8;
  constexpr int32_t max_message_size = 0x4000000;

  const auto read_size = [](const std::string &data) {
    int32_t size = 0;
    std::memcpy(&size, data.data(), sizeof(size));
    return size;
  };

  // The first packet of a connection. Anything left from the previous one has
  // no use anymore.
  if (packet.size() >= sizeof(int32_t) &&
      read_size(packet) == client_header_size) {
    this->received_.clear();
    this->handle_client_header(packet);
    return;
  }

  this->received_ += packet;
  while (this->received_.size() >= sizeof(int32_t)) {
    const int32_t size = read_size(this->received_);
    if (size <= 0) {
      this->received_.clear();
      raw_reply reply(std::string(4, '\0'));
      this->send_reply(&reply);
      return;
    }
    if (size > max_message_size) {
      this->received_.clear();
      printf("[DW]: [lobby]: ERROR! received a malformed message.\n");
      return;
    }

    const size_t total_size = sizeof(size) + static_cast<size_t>(size);
    if (this->received_.size() < total_size) {
      return; // The rest is still on its way
    }

    const std::string message = this->received_.substr(0, total_size);
    this->received_.erase(0, total_size);
    this->handle_message(message);
  }
}

void lobby_server::handle_client_header(const std::string &packet) {
#ifndef NDEBUG
  printf("[DW]: [lobby]: received client_header_ack.\n");
#endif

  this->discard_output();
  encrypted_reply::reset_message_count();
  reset_packet_hash();

  constexpr size_t header_size = 2 * sizeof(int32_t);
  queue_packet_to_hash(packet.substr(std::min(header_size, packet.size())));

  const std::string packet_2(
      "\x16\x00\x00\x00\xab\x81\xd2\x00\x00\x00\x13\x37\x13\x37\x13\x37"
      "\x13\x37\x13\x37\x13\x37\x13\x37\x13\x37",
      26);
  queue_packet_to_hash(packet_2);

  raw_reply reply(packet_2);
  this->send_reply(&reply);
#ifndef NDEBUG
  printf("[DW]: [lobby]: sending server_header_ack.\n");
#endif
}

void lobby_server::handle_message(const std::string &message) {
  constexpr size_t hash_size = 8;

  byte_buffer buffer(message);
  buffer.set_use_data_types(false);

  int32_t size = 0;
  uint8_t check_ab = 0, type = 0;
  buffer.read_int32(&size);
  buffer.read_ubyte(&check_ab);
  buffer.read_ubyte(&type);

  if (check_ab == 0xAB && type == 0x82 && message.size() > hash_size) {
#ifndef NDEBUG
    printf("[DW]: [lobby]: received client_auth.\n");
#endif
    // The last 8 bytes are probably a hash
    queue_packet_to_hash(message.substr(0, message.size() - hash_size));
    derive_keys_s1();

    raw_reply reply(std::string("\x0A\x00\x00\x00\xAB\x83", 6) +
                    get_response_id());
    this->send_reply(&reply);

#ifndef NDEBUG
    printf("[DW]: [lobby]: sending server_auth_done.\n");
#endif
    return;
  }

  if (check_ab == 0xAB && type == 0x85) {
    uint32_t msg_count = 0;
    char seed[16]{};
    if (buffer.read_uint32(&msg_count) && buffer.read(sizeof(seed), seed)) {
      const std::string enc = buffer.get_remaining();
      if (enc.size() > hash_size) {
        byte_buffer serv(utils::cryptography::aes::decrypt(
            enc.substr(0, enc.size() - hash_size),
            std::string(seed, sizeof(seed)), get_decrypt_key()));
        serv.set_use_data_types(false);

        uint32_t serv_size = 0;
        uint8_t magic = 0; // 0x86
        uint8_t service_id = 0;
        if (serv.read_uint32(&serv_size) && serv.read_ubyte(&magic) &&
            serv.read_ubyte(&service_id)) {
          this->call_service(service_id, serv.get_remaining());
          return;
        }
      }
    }
  }

  printf("[DW]: [lobby]: ERROR! received unk message.\n");
}

void lobby_server::call_service(const uint8_t id, const std::string &data) {
  const auto &it = this->services_.find(id);

  if (it != this->services_.end()) {
    it->second->exec_task(this, data);
  } else {
    printf("[DW]: [lobby]: missing service '%s'\n",
           utils::string::va("%d", id));

    // return no error
    byte_buffer buffer(data);
    uint8_t task_id{};
    buffer.read_ubyte(&task_id);

    this->create_reply(task_id).send();
  }
}
} // namespace demonware
