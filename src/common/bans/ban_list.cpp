#include "ban_list.hpp"

#include <utils/json.hpp>

#include <algorithm>
#include <charconv>
#include <format>

namespace bans {
namespace {
std::optional<std::string> read_text(const rapidjson::Value &object,
                                     const char *name) {
  const auto member = object.FindMember(name);
  if (member == object.MemberEnd() || !member->value.IsString()) {
    return std::nullopt;
  }
  return std::string(member->value.GetString(),
                     member->value.GetStringLength());
}

std::optional<uint64_t> parse_player_id(const std::string &text) {
  uint64_t id = 0;
  const char *end = text.data() + text.size();
  const auto [ptr, error] = std::from_chars(text.data(), end, id, 16);
  return error == std::errc{} && ptr == end ? std::optional(id) : std::nullopt;
}
} // namespace

std::optional<ban_list> ban_list::parse(const std::string &json) {
  rapidjson::Document document;
  document.Parse(json.data(), json.size());
  if (document.HasParseError() || !document.IsArray()) {
    return std::nullopt;
  }

  ban_list list{};
  for (const rapidjson::Value &item : document.GetArray()) {
    if (!item.IsObject()) {
      return std::nullopt;
    }

    const auto number = item.FindMember("number");
    const std::optional<std::string> id_text = read_text(item, "player_id");
    const std::optional<uint64_t> player_id =
        id_text ? parse_player_id(*id_text) : std::nullopt;
    if (number == item.MemberEnd() || !number->value.IsUint() || !player_id) {
      return std::nullopt;
    }

    const auto created = item.FindMember("created");
    list.bans_.push_back(
        {.number = number->value.GetUint(),
         .player_id = *player_id,
         .hardware_id = read_text(item, "hardware_id").value_or(""),
         .name = read_text(item, "name").value_or(""),
         .reason = read_text(item, "reason").value_or(""),
         .created = created != item.MemberEnd() && created->value.IsInt64()
                        ? created->value.GetInt64()
                        : 0});
  }
  return list;
}

std::string ban_list::serialize() const {
  rapidjson::StringBuffer buffer;
  rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
  const auto write_text = [&writer](const char *name, const std::string &text) {
    writer.Key(name);
    writer.String(text.data(), static_cast<rapidjson::SizeType>(text.size()));
  };

  writer.StartArray();
  for (const ban &entry : this->bans_) {
    writer.StartObject();
    writer.Key("number");
    writer.Uint(entry.number);
    write_text("player_id", std::format("{:x}", entry.player_id));
    write_text("hardware_id", entry.hardware_id);
    write_text("name", entry.name);
    write_text("reason", entry.reason);
    writer.Key("created");
    writer.Int64(entry.created);
    writer.EndObject();
  }
  writer.EndArray();
  return {buffer.GetString(), buffer.GetSize()};
}

const ban *ban_list::find(const uint64_t player_id,
                          const std::optional<std::string> &hardware_id) const {
  const auto entry = std::ranges::find_if(this->bans_, [&](const ban &b) {
    return b.player_id == player_id || (hardware_id && !hardware_id->empty() &&
                                        b.hardware_id == *hardware_id);
  });
  return entry == this->bans_.end() ? nullptr : &*entry;
}

const ban &ban_list::add(ban entry) {
  entry.number = 1;
  for (const ban &existing : this->bans_) {
    entry.number = std::max(entry.number, existing.number + 1);
  }
  return this->bans_.emplace_back(std::move(entry));
}

bool ban_list::remove(const uint32_t number) {
  return std::erase_if(this->bans_, [number](const ban &b) {
           return b.number == number;
         }) > 0;
}
} // namespace bans
