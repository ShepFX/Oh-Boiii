#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include <game/utils.hpp>

#include <utils/concurrency.hpp>
#include <utils/hook.hpp>
#include <utils/io.hpp>

// With demo_enabled 1 the server records each match as a Theater film. The game
// means to send it to its online storage while the match runs, which a
// dedicated server never gets to. So the film is saved to a file here instead.
namespace dedicated::films {
namespace {
constexpr int RECORDING = 1;

struct film {
  std::filesystem::path path;
  std::ofstream file;
  uint64_t size = 0;
};

// The game writes from another thread than it starts and finishes on
utils::concurrency::container<film> current_film;

utils::hook::detour start_hook;
utils::hook::detour write_hook;
utils::hook::detour finish_hook;

const std::filesystem::path &get_folder() {
  static const std::filesystem::path folder =
      game::get_game_path() / "boiii_players" / "user" / "demos";
  return folder;
}

std::filesystem::path get_unfinished_path(const film &film) {
  std::filesystem::path path = film.path;
  path += ".part";
  return path;
}

bool is_recording() {
  return *reinterpret_cast<const int *>(0x14A8FEB98_g) == RECORDING;
}

// Like "2026-12-27_20-15-03_mp_nuketown_x_tdm.demo"
std::string make_name() {
  const std::time_t now = std::time(nullptr);
  std::tm local_time{};
  localtime_s(&local_time, &now);

  std::ostringstream name;
  name << std::put_time(&local_time, "%Y-%m-%d_%H-%M-%S");
  for (const auto &part : {game::get_mapname(), game::gametype()}) {
    if (part && !part->empty()) {
      name << '_' << *part;
    }
  }
  name << ".demo";
  return name.str();
}

void close(film &film) {
  if (film.file.is_open()) {
    film.file.close();

    std::error_code error;
    if (film.file) {
      std::filesystem::rename(get_unfinished_path(film), film.path, error);
    }

    if (!film.file || error) {
      printf("[ Films ] Couldn't save %s, is the disk full?\n",
             film.path.string().data());
    } else {
      printf("[ Films ] Saved %s (%.1f MB)\n", film.path.string().data(),
             static_cast<double>(film.size) / (1024.0 * 1024.0));
    }
  }

  film = {};
}

void start_stub() {
  start_hook.invoke<void>();

  if (is_recording()) {
    current_film.access([](film &film) {
      close(film);
      film.path = get_folder() / make_name();
    });
  }
}

void write_stub(const char *data, const uint32_t size) {
  current_film.access([&](film &film) {
    if (film.path.empty()) {
      return;
    }

    // The first data comes with the first player
    if (film.size == 0) {
      utils::io::create_directory(get_folder());
      film.file.open(get_unfinished_path(film),
                     std::ios::binary | std::ios::trunc);
      if (film.file) {
        printf("[ Films ] Recording %s\n",
               film.path.filename().string().data());
      } else {
        printf("[ Films ] Couldn't create %s\n", film.path.string().data());
        film.path.clear();
        return;
      }
    }

    film.file.write(data, size);
    film.size += size;
  });

  write_hook.invoke<void>(data, size);
}

void finish_stub(const bool unknown) {
  // It's also called when nothing is recorded, and can put the end off
  const bool was_recording = is_recording();
  if (was_recording) {
    current_film.access([](film &film) {
      // The end alone can't be played, so a match nobody joined isn't saved
      if (film.size == 0) {
        film.path.clear();
      }
    });
  }

  finish_hook.invoke<void>(unknown);

  if (was_recording && !is_recording()) {
    current_film.access(close);
  }
}

// What a server that crashed left behind can't be played
void remove_unfinished_films() {
  std::error_code error;
  for (const auto &entry :
       std::filesystem::directory_iterator(get_folder(), error)) {
    if (entry.path().filename().string().ends_with(".demo.part")) {
      std::filesystem::remove(entry.path(), error);
    }
  }
}
} // namespace

struct component final : server_component {
  DEFINE_COMPONENT_NAME("films");

  void post_unpack() override {
    remove_unfinished_films();

    start_hook.create(0x140686140_g, start_stub);
    write_hook.create(0x140676C80_g, write_stub);
    finish_hook.create(0x140671640_g, finish_stub);
  }
};
} // namespace dedicated::films

REGISTER_COMPONENT(dedicated::films::component)
