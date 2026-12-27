#include <std_include.hpp>

#include "compiler.hpp"
#include "emitter.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>

#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utils/nt.hpp>

namespace gsc {
namespace compiler {
namespace {
std::string try_read_file(const std::filesystem::path &path) {
  std::error_code ec;
  if (std::filesystem::exists(path, ec)) {
    std::ifstream f(path, std::ios::binary);
    if (f.is_open()) {
      return {(std::istreambuf_iterator<char>(f)),
              std::istreambuf_iterator<char>()};
    }
  }
  return {};
}

std::pair<std::string, std::string>
resolve_insert_file(const std::string &insert_path,
                    const std::string &source_file) {
  std::string norm_path = insert_path;
  for (char &c : norm_path) {
    if (c == '\\') {
      c = '/';
    }
  }

  // 1) Relative to source file + walk up parents
  const std::filesystem::path src_dir =
      std::filesystem::path(source_file).parent_path();
  std::filesystem::path candidate = src_dir / norm_path;
  std::string result = try_read_file(candidate);
  if (!result.empty()) {
    return {result, candidate.generic_string()};
  }

  std::filesystem::path parent = src_dir;
  for (int32_t depth = 0; depth < 10 && parent.has_parent_path(); depth++) {
    parent = parent.parent_path();
    candidate = parent / norm_path;
    result = try_read_file(candidate);
    if (!result.empty()) {
      return {result, candidate.generic_string()};
    }
  }

  try {
    // 2) AppData: %localappdata%/boiii/data/ and data/scripts/
    const std::filesystem::path &appdata_data = game::get_data_path();
    candidate = appdata_data / norm_path;
    result = try_read_file(candidate);
    if (!result.empty()) {
      return {result, candidate.generic_string()};
    }

    candidate = appdata_data / "scripts" / norm_path;
    result = try_read_file(candidate);
    if (!result.empty()) {
      return {result, candidate.generic_string()};
    }

    // 3) Game folder: boiii/ and boiii/scripts/
    const std::filesystem::path &host_boiii = game::get_boiii_dir_path();
    candidate = host_boiii / norm_path;
    result = try_read_file(candidate);
    if (!result.empty()) {
      return {result, candidate.generic_string()};
    }

    candidate = host_boiii / "scripts" / norm_path;
    result = try_read_file(candidate);
    if (!result.empty()) {
      return {result, candidate.generic_string()};
    }
  } catch (...) {
  }

  return {{}, {}};
}

using define_map = std::unordered_map<std::string, std::string>;
using func_define_map =
    std::unordered_map<std::string,
                       std::pair<std::vector<std::string>, std::string>>;

// Steps over a string literal, starting at its opening quote
size_t skip_string(const std::string_view text, size_t pos) {
  for (++pos; pos < text.size() && text[pos] != '"'; ++pos) {
    if (text[pos] == '\\') {
      ++pos;
    }
  }
  return std::min(pos + 1, text.size());
}

bool is_word_char(const char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

size_t skip_word(const std::string_view text, size_t pos) {
  while (pos < text.size() && is_word_char(text[pos])) {
    ++pos;
  }
  return pos;
}

// Where a `//` comment starts, or the end of the text if it has none
size_t find_line_comment(const std::string_view text) {
  for (size_t pos = 0; pos < text.size();) {
    if (text[pos] == '"') {
      pos = skip_string(text, pos);
    } else if (text.substr(pos).starts_with("//")) {
      return pos;
    } else {
      ++pos;
    }
  }
  return text.size();
}

// Expands the macros in one line of script, the way C does: strings and
// comments are left alone, the result of a macro is searched for more macros,
// and a macro is never expanded inside itself.
class macro_expander {
public:
  macro_expander(const define_map &defines, const func_define_map &func_defines,
                 const std::string &filename, const int32_t line_number)
      : defines_(defines), func_defines_(func_defines), filename_(filename),
        line_number_(line_number) {}

  std::string expand(const std::string_view text) {
    std::string result;
    result.reserve(text.size());

    for (size_t pos = 0; pos < text.size();) {
      const size_t start = pos;
      const char c = text[pos];
      if (c == '"') {
        pos = skip_string(text, pos);
      } else if (text.substr(pos).starts_with("//")) {
        pos = text.size();
      } else if (!is_word_char(c)) {
        ++pos;
      } else {
        pos = skip_word(text, pos);
        // Numbers such as `0xFF` are not names
        if (std::isdigit(static_cast<unsigned char>(c)) == 0 &&
            expand_name(text, std::string(text.substr(start, pos - start)), pos,
                        result)) {
          continue;
        }
      }
      result += text.substr(start, pos - start);
    }

    return result;
  }

private:
  const define_map &defines_;
  const func_define_map &func_defines_;
  const std::string &filename_;
  int32_t line_number_;
  std::vector<std::string> active_;

  // Adds the expansion of `name` to `result`. `pos` is where the name ends, and
  // moves past the arguments of a macro that takes some.
  bool expand_name(const std::string_view text, const std::string &name,
                   size_t &pos, std::string &result) {
    if (std::ranges::find(active_, name) != active_.end()) {
      return false;
    }

    if (pos < text.size() && text[pos] == '(') {
      const auto macro = func_defines_.find(name);
      size_t end = pos;
      std::vector<std::string> args;
      if (macro != func_defines_.end() && read_arguments(text, end, args)) {
        const auto &[params, body] = macro->second;
        for (std::string &arg : args) {
          arg = expand(arg);
        }
        result += expand_inside(name, substitute(body, params, args));
        pos = end;
        return true;
      }
    }

    if (const auto macro = defines_.find(name); macro != defines_.end()) {
      result += expand_inside(name, macro->second);
      return true;
    }
    if (name == "__FILE__") {
      result += "\"" + filename_ + "\"";
      return true;
    }
    if (name == "__LINE__") {
      result += std::to_string(line_number_);
      return true;
    }
    return false;
  }

  std::string expand_inside(const std::string &name, const std::string &body) {
    active_.push_back(name);
    std::string result = expand(body);
    active_.pop_back();
    return result;
  }

  // Reads `(a, b)`, starting at the bracket. Fails if it isn't closed on this
  // line.
  static bool read_arguments(const std::string_view text, size_t &pos,
                             std::vector<std::string> &args) {
    const auto add = [&args](std::string_view arg) {
      const size_t first = arg.find_first_not_of(" \t");
      const size_t last = arg.find_last_not_of(" \t");
      args.emplace_back(first == std::string_view::npos
                            ? std::string_view{}
                            : arg.substr(first, last - first + 1));
    };

    int32_t depth = 0;
    size_t start = pos + 1;
    for (size_t i = pos; i < text.size();) {
      const char c = text[i];
      if (c == '"') {
        i = skip_string(text, i);
        continue;
      }
      if (c == '(' || c == '[' || c == '{') {
        ++depth;
      } else if (c == ')' || c == ']' || c == '}') {
        --depth;
      }
      if (depth == 0 || (depth == 1 && c == ',')) {
        add(text.substr(start, i - start));
        start = i + 1;
      }
      ++i;
      if (depth == 0) {
        pos = i;
        return true;
      }
    }
    return false;
  }

  static std::string substitute(const std::string_view body,
                                const std::vector<std::string> &params,
                                const std::vector<std::string> &args) {
    std::string result;
    for (size_t pos = 0; pos < body.size();) {
      const size_t start = pos;
      if (body[pos] == '"') {
        pos = skip_string(body, pos);
      } else if (is_word_char(body[pos])) {
        pos = skip_word(body, pos);
      } else {
        ++pos;
      }

      const std::string_view part = body.substr(start, pos - start);
      const size_t index = std::ranges::find(params, part) - params.begin();
      result += index < params.size() && index < args.size()
                    ? std::string_view(args[index])
                    : part;
    }
    return result;
  }
};

// Internal preprocessor - shares macro tables across recursive #insert calls
std::string preprocess_impl(const std::string &source,
                            const std::string &filename,
                            std::unordered_set<std::string> &included_files,
                            std::string &error, define_map &defines,
                            func_define_map &func_defines,
                            std::vector<int32_t> &line_map) {
  const std::string canon = std::filesystem::path(filename).generic_string();
  if (included_files.contains(canon)) {
    return {};
  }
  included_files.insert(canon);

  // Conditional compilation state
  struct cond_state {
    bool active;
    bool has_matched;
  };
  std::vector<cond_state> cond_stack;

  const std::function<bool()> is_skipping = [&cond_stack]() -> bool {
    return std::ranges::any_of(cond_stack,
                               [](const cond_state &c) { return !c.active; });
  };

  const std::function<bool(const std::string &name)> is_macro_defined =
      [&](const std::string &name) -> bool {
    return defines.contains(name) || func_defines.contains(name);
  };

  std::istringstream stream(source);
  std::string output;
  output.reserve(source.size());
  std::string line;
  int32_t line_number = 0;
  int32_t next_line_number = 1;

  // Notes which line of the script each new line of output came from. Inserted
  // files count as the line that inserted them.
  size_t mapped = 0;
  const auto map_output_lines = [&] {
    for (; mapped < output.size(); ++mapped) {
      if (output[mapped] == '\n') {
        line_map.push_back(line_number);
      }
    }
  };

  while (std::getline(stream, line)) {
    map_output_lines();
    line_number = next_line_number++;
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }

    // Backslash line continuation - count joined lines to preserve line
    // numbers
    int32_t continuation_count = 0;
    while (!line.empty() && line.back() == '\\') {
      line.pop_back();
      while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) {
        line.pop_back();
      }
      line += ' ';
      std::string next_line;
      if (!std::getline(stream, next_line)) {
        break;
      }
      next_line_number++;
      if (!next_line.empty() && next_line.back() == '\r') {
        next_line.pop_back();
      }
      size_t nws = next_line.find_first_not_of(" \t");
      if (nws != std::string::npos) {
        line += next_line.substr(nws);
      }
      continuation_count++;
    }

    size_t first_nonws = line.find_first_not_of(" \t");
    if (first_nonws != std::string::npos && line[first_nonws] == '#') {
      std::string trimmed = line.substr(first_nonws);

      // Extract directive name for conditional handling
      auto extract_directive_arg = [](const std::string &dir,
                                      size_t prefix_len) -> std::string {
        std::string rest = dir.substr(prefix_len);
        size_t i = 0;
        for (; i < rest.size() && (rest[i] == ' ' || rest[i] == '\t'); ++i) {
        }
        size_t start = i;
        for (; i < rest.size() &&
               (std::isalnum(static_cast<unsigned char>(rest[i])) ||
                rest[i] == '_');
             ++i) {
        }
        return rest.substr(start, i - start);
      };

      // Conditional compilation directives must be processed even when
      // skipping
      if (trimmed.starts_with("#ifdef")) {
        std::string macro = extract_directive_arg(trimmed, 6);
        bool defined = is_macro_defined(macro);
        bool parent_active = !is_skipping();
        cond_stack.push_back({.active = parent_active && defined,
                              .has_matched = parent_active && defined});
        output += '\n';
        for (int32_t ci = 0; ci < continuation_count; ci++) {
          output += '\n';
        }
        continue;
      }
      if (trimmed.starts_with("#ifndef")) {
        std::string macro = extract_directive_arg(trimmed, 7);
        bool defined = is_macro_defined(macro);
        bool parent_active = !is_skipping();
        cond_stack.push_back({.active = parent_active && !defined,
                              .has_matched = parent_active && !defined});
        output += '\n';
        for (int32_t ci = 0; ci < continuation_count; ci++) {
          output += '\n';
        }
        continue;
      }
      if (trimmed.starts_with("#else")) {
        if (!cond_stack.empty()) {
          cond_state &top = cond_stack.back();
          // Check if parent scope is active
          bool parent_active = true;
          for (size_t ci = 0; ci + 1 < cond_stack.size(); ci++) {
            if (!cond_stack[ci].active) {
              parent_active = false;
              break;
            }
          }
          top.active = parent_active && !top.has_matched;
        }
        output += '\n';
        for (int32_t ci = 0; ci < continuation_count; ci++) {
          output += '\n';
        }
        continue;
      }
      if (trimmed.starts_with("#endif")) {
        if (!cond_stack.empty()) {
          cond_stack.pop_back();
        }
        output += '\n';
        for (int32_t ci = 0; ci < continuation_count; ci++) {
          output += '\n';
        }
        continue;
      }

      // All other directives are skipped when inside a false conditional
      // block
      if (is_skipping()) {
        output += '\n';
        for (int32_t ci = 0; ci < continuation_count; ci++) {
          output += '\n';
        }
        continue;
      }

      if (trimmed.starts_with("#undef")) {
        std::string macro = extract_directive_arg(trimmed, 6);
        defines.erase(macro);
        func_defines.erase(macro);
        output += '\n';
        for (int32_t ci = 0; ci < continuation_count; ci++) {
          output += '\n';
        }
        continue;
      }

      if (trimmed.starts_with("#define")) {
        std::string rest = trimmed.substr(7);
        size_t i = 0;
        for (; i < rest.size() && (rest[i] == ' ' || rest[i] == '\t'); ++i) {
        }
        size_t name_start = i;
        for (; i < rest.size() &&
               (std::isalnum(static_cast<unsigned char>(rest[i])) != 0 ||
                rest[i] == '_');
             ++i) {
        }
        std::string macro_name = rest.substr(name_start, i - name_start);

        if (macro_name.empty()) {
          output += '\n'; // keep line numbers
          continue;
        }

        if (i < rest.size() && rest[i] == '(') {
          i++;
          std::vector<std::string> params;
          while (i < rest.size() && rest[i] != ')') {
            for (; i < rest.size() &&
                   (rest[i] == ' ' || rest[i] == '\t' || rest[i] == ',');
                 ++i) {
            }
            size_t ps = i;
            for (; i < rest.size() && rest[i] != ',' && rest[i] != ')' &&
                   rest[i] != ' ';
                 ++i) {
            }
            if (i > ps) {
              params.push_back(rest.substr(ps, i - ps));
            }
          }
          if (i < rest.size()) {
            i++;
          }
          for (; i < rest.size() && (rest[i] == ' ' || rest[i] == '\t'); ++i) {
          }
          std::string body = rest.substr(i);
          body = body.substr(0, find_line_comment(body));
          while (!body.empty() && (body.back() == ' ' || body.back() == '\t')) {
            body.pop_back();
          }
          func_defines[macro_name] = {params, body};
        } else {
          for (; i < rest.size() && (rest[i] == ' ' || rest[i] == '\t'); ++i) {
          }
          std::string value = rest.substr(i);
          value = value.substr(0, find_line_comment(value));
          while (!value.empty() &&
                 (value.back() == ' ' || value.back() == '\t')) {
            value.pop_back();
          }
          defines[macro_name] = value;
        }

        output += '\n';
        for (int32_t ci = 0; ci < continuation_count; ci++) {
          output += '\n';
        }
        continue;
      }

      if (trimmed.starts_with("#insert")) {
        std::string rest = trimmed.substr(7);
        size_t i = 0;
        for (; i < rest.size() && (rest[i] == ' ' || rest[i] == '\t'); ++i) {
        }
        std::string insert_path = rest.substr(i);
        while (!insert_path.empty() &&
               (insert_path.back() == ';' || insert_path.back() == ' ' ||
                insert_path.back() == '\t')) {
          insert_path.pop_back();
        }

        const auto [file_content, resolved_path] =
            resolve_insert_file(insert_path, filename);
        if (!file_content.empty()) {
          std::vector<int32_t> inserted_lines;
          std::string inserted =
              preprocess_impl(file_content, resolved_path, included_files,
                              error, defines, func_defines, inserted_lines);
          output += inserted;
          if (!inserted.empty() && inserted.back() != '\n') {
            output += '\n';
          }
        } else {
          try {
            std::string normalized_path = insert_path;
            std::replace(normalized_path.begin(), normalized_path.end(), '\\',
                         '/');
            const std::filesystem::path manual_path =
                game::get_data_path() / normalized_path;
            fprintf(stderr,
                    "^3[GSC] Missing #insert file '%s'. Download or create the "
                    ".gsh file and place it manually at:\n^3  %s\n",
                    insert_path.c_str(), manual_path.string().c_str());
            fflush(stderr);
          } catch (...) {
            fprintf(stderr,
                    "^3[GSC] Missing #insert file '%s'. Place the .gsh file "
                    "under '%%LOCALAPPDATA%%/boiii/data' using the same "
                    "relative path.\n",
                    insert_path.c_str());
            fflush(stderr);
          }
          output += '\n';
        }
        continue;
      }
    }

    // Skip code lines inside false conditional blocks
    if (is_skipping()) {
      output += '\n';
      for (int32_t ci = 0; ci < continuation_count; ci++) {
        output += '\n';
      }
      continue;
    }

    const std::string processed =
        macro_expander(defines, func_defines, filename, line_number)
            .expand(line);

    output += processed;
    output += '\n';
    for (int32_t ci = 0; ci < continuation_count; ci++) {
      output += '\n';
    }
  }

  map_output_lines();
  return output;
}

std::string preprocess(const std::string &source, const std::string &filename,
                       std::unordered_set<std::string> &included_files,
                       std::string &error, std::vector<int32_t> &line_map) {
  define_map defines;
  func_define_map func_defines;

  // __DATE__ / __TIME__
  {
    auto now =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm lt{};
    localtime_s(&lt, &now);
    char date_buf[32];
    char time_buf[32];
    std::strftime(date_buf, sizeof(date_buf), "%b %d %Y", &lt);
    std::strftime(time_buf, sizeof(time_buf), "%H:%M:%S", &lt);
    defines["__DATE__"] = std::string("\"") + date_buf + "\"";
    defines["__TIME__"] = std::string("\"") + time_buf + "\"";
  }

  defines["SERVER_FRAME"] = ".05";
  defines["CLIENT_FRAME"] = ".016";
  defines["WAIT_SERVER_FRAME"] = "{wait(SERVER_FRAME);}";
  defines["WAIT_CLIENT_FRAME"] = "{wait(CLIENT_FRAME);}";

  defines["VERSION_SHIP"] = "0";
  defines["VERSION_DLC1"] = "1";
  defines["VERSION_DLC2"] = "2";
  defines["VERSION_DLC3"] = "3";
  defines["VERSION_DLC4"] = "4";
  defines["VERSION_TU"] = "5";

  func_defines["REGISTER_SYSTEM"] = {
      {"__sys", "__func_init_preload", "__reqs"},
      "function autoexec __init__sytem__() { "
      "system::register(__sys,__func_init_preload,undefined,__reqs); }"};
  func_defines["REGISTER_SYSTEM_EX"] = {
      {"__sys", "__func_init_preload", "__func_init_postload", "__reqs"},
      "function autoexec __init__sytem__() { "
      "system::register(__sys,__func_init_preload,__func_init_postload,__"
      "reqs);"
      " }"};

  func_defines["IS_TRUE"] = {{"__a"}, "( isdefined( __a ) && __a )"};
  func_defines["DEFAULT"] = {{"__var", "__default"},
                             "if(!isdefined(__var))__var=__default"};
  func_defines["DEFAULT2"] = {{"__var", "__default1", "__default2"},
                              "if(!isdefined(__var))__var=(isdefined(__"
                              "default1)?__default1:__default2)"};
  func_defines["VAL"] = {{"__var", "__default"},
                         "(isdefined(__var)?__var:__default)"};
  func_defines["IS_EQUAL"] = {{"__a", "__b"}, "( __a === __b )"};
  func_defines["SQR"] = {{"__var"}, "( (__var) * (__var) )"};
  func_defines["ARRAY_ADD"] = {
      {"__array", "__item"},
      "if(!isdefined(__array))__array=[]; __array[__array.size]=__item;"};
  func_defines["SPAWNFLAG"] = {
      {"__e", "__f"},
      "(isdefined(__e.spawnflags)&&((__e.spawnflags & __f) == __f))"};
  func_defines["RGB"] = {{"__r", "__g", "__b"}, "(__r/255,__g/255,__b/255)"};
  func_defines["FLAT_ORIGIN"] = {{"__origin"},
                                 "( __origin[0], __origin[1], 0 )"};
  func_defines["FLAT_ANGLES"] = {{"__angles"}, "( 0, __angles[1], 0 )"};

  defines["HORIZONTAL_ALIGN_SUBLEFT"] = "0";
  defines["HORIZONTAL_ALIGN_LEFT"] = "1";
  defines["HORIZONTAL_ALIGN_CENTER"] = "2";
  defines["HORIZONTAL_ALIGN_RIGHT"] = "3";
  defines["HORIZONTAL_ALIGN_FULLSCREEN"] = "4";
  defines["HORIZONTAL_ALIGN_NOSCALE"] = "5";
  defines["HORIZONTAL_ALIGN_TO640"] = "6";
  defines["HORIZONTAL_ALIGN_CENTER_SAFEAREA"] = "7";
  defines["VERTICAL_ALIGN_SUBTOP"] = "0";
  defines["VERTICAL_ALIGN_TOP"] = "1";
  defines["VERTICAL_ALIGN_CENTER"] = "2";
  defines["VERTICAL_ALIGN_BOTTOM"] = "3";
  defines["VERTICAL_ALIGN_FULLSCREEN"] = "4";
  defines["VERTICAL_ALIGN_NOSCALE"] = "5";
  defines["VERTICAL_ALIGN_TO480"] = "6";
  defines["VERTICAL_ALIGN_CENTER_SAFEAREA"] = "7";

  return preprocess_impl(source, filename, included_files, error, defines,
                         func_defines, line_map);
}

struct addcommand_callback_entry {
  std::string command_name;
  std::string callback_expr;
  int32_t line;
  int32_t column;
};

std::string to_lower_copy(std::string value) {
  std::ranges::transform(
      value.begin(), value.end(), value.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string quote_gsc_string(const std::string &value) {
  std::string result = "\"";
  result.reserve(value.size() + 2);

  for (const char c : value) {
    switch (c) {
    case '\\':
      result += "\\\\";
      break;
    case '"':
      result += "\\\"";
      break;
    case '\n':
      result += "\\n";
      break;
    case '\r':
      result += "\\r";
      break;
    case '\t':
      result += "\\t";
      break;
    default:
      result += c;
      break;
    }
  }

  result += '"';
  return result;
}

std::string func_ref_to_source(const ast_ptr &node) {
  if (!node || node->type != node_type::n_func_ref) {
    return {};
  }

  if (!node->children.empty() && !node->children[0]->value.empty()) {
    return node->children[0]->value + "::" + node->value;
  }

  return node->value;
}

void collect_addcommand_callbacks(
    const ast_ptr &node,
    std::unordered_map<std::string, addcommand_callback_entry> &entries,
    std::string &error) {
  if (!node || !error.empty()) {
    return;
  }

  if (node->type == node_type::n_expression_stmt && !node->children.empty()) {
    const std::shared_ptr<ast_node> &expr = node->children[0];
    if (expr && expr->type == node_type::n_call && expr->children.size() >= 2) {
      std::string call_name = to_lower_copy(expr->value);
      const bool is_local_call = expr->children[0]->value.empty();
      if (is_local_call && call_name == "addcommand") {
        const std::vector<std::shared_ptr<ast_node>> &args =
            expr->children[1]->children;
        if (args.size() == 2) {
          if (!args[0] || args[0]->type != node_type::n_string) {
            error =
                "addcommand callback form requires a string literal command "
                "name as its first argument";
            return;
          }

          if (!args[1] || args[1]->type != node_type::n_func_ref) {
            error =
                "addcommand callback form requires a function reference like "
                "::callback as its second argument";
            return;
          }

          addcommand_callback_entry entry{
              .command_name = args[0]->value,
              .callback_expr = func_ref_to_source(args[1]),
              .line = expr->line,
              .column = expr->column,
          };

          const std::string entry_key = to_lower_copy(entry.command_name);
          const auto existing = entries.find(entry_key);
          if (existing != entries.end() &&
              existing->second.callback_expr != entry.callback_expr) {
            error = "addcommand callback for '" + entry.command_name +
                    "' conflicts with an earlier callback registration";
            return;
          }

          entries[entry_key] = std::move(entry);
        }
      }
    }
  }

  for (const std::shared_ptr<ast_node> &child : node->children) {
    collect_addcommand_callbacks(child, entries, error);
  }
}

std::string build_addcommand_dispatch_source(
    const std::vector<addcommand_callback_entry> &entries) {
  if (entries.empty()) {
    return {};
  }

  std::string source;
  source += "private function __codex_addcommand_build_args(tokens)\n";
  source += "{\n";
  source += "    args = [];\n";
  source += "    if (!isdefined(tokens))\n";
  source += "    {\n";
  source += "        return args;\n";
  source += "    }\n";
  source += '\n';
  source += "    for (i = 1; i < tokens.size; i++)\n";
  source += "    {\n";
  source += "        args[args.size] = tokens[i];\n";
  source += "    }\n";
  source += '\n';
  source += "    return args;\n";
  source += "}\n";
  source += '\n';
  source += "private function __codex_addcommand_dispatch_loop()\n";
  source += "{\n";
  source += "    for (;;)\n";
  source += "    {\n";
  source += "        handled = false;\n";
  source += '\n';

  for (const auto &entry : entries) {
    source += "        cmd = getcommand(" +
              quote_gsc_string(entry.command_name) + ");\n";
    source += "        if (isdefined(cmd) && cmd != \"\")\n";
    source += "        {\n";
    source += "            tokens = strtok(cmd, \" \");\n";
    source += "            args = __codex_addcommand_build_args(tokens);\n";
    source += "            " + entry.callback_expr + "(args);\n";
    source += "            handled = true;\n";
    source += "        }\n";
    source += '\n';
  }

  source += "        if (!handled)\n";
  source += "        {\n";
  source += "            wait 0.05;\n";
  source += "        }\n";
  source += "    }\n";
  source += "}\n";
  source += '\n';
  source +=
      "autoexec private function __codex_addcommand_dispatch_bootstrap()\n";
  source += "{\n";
  source += "    thread __codex_addcommand_dispatch_loop();\n";
  source += "}\n";

  return source;
}

bool append_generated_addcommand_dispatch(const ast_ptr &root,
                                          const std::string &filename,
                                          std::string &error) {
  std::unordered_map<std::string, addcommand_callback_entry> entry_map;
  collect_addcommand_callbacks(root, entry_map, error);
  if (!error.empty() || entry_map.empty()) {
    return error.empty();
  }

  std::vector<addcommand_callback_entry> entries;
  entries.reserve(entry_map.size());
  for (const auto &[_, entry] : entry_map) {
    entries.push_back(entry);
  }

  std::sort(entries.begin(), entries.end(),
            [](const addcommand_callback_entry &lhs,
               const addcommand_callback_entry &rhs) {
              return lhs.command_name < rhs.command_name;
            });

  const std::string generated_source =
      build_addcommand_dispatch_source(entries);
  if (generated_source.empty()) {
    return true;
  }

  const lexer_result generated_lex = tokenize(generated_source);
  if (!generated_lex.success) {
    error = "internal addcommand callback generation failed while tokenizing "
            "for '" +
            filename + "': " + generated_lex.error;
    return false;
  }

  const parse_result generated_parse = parse(generated_lex.tokens);
  if (!generated_parse.success) {
    error =
        "internal addcommand callback generation failed while parsing for '" +
        filename + "': " + generated_parse.error;
    return false;
  }

  if (!generated_parse.root) {
    error = "internal addcommand callback generation produced an empty script "
            "for '" +
            filename + "'";
    return false;
  }

  for (const auto &child : generated_parse.root->children) {
    root->children.push_back(child);
  }

  return true;
}
} // namespace

static compile_result compile_script(game::scr::scriptInstance_t inst,
                                     const std::string &source,
                                     const std::string &filename) {
  compile_result result{};

  // Step 0: Preprocess (#define, #insert)
  std::unordered_set<std::string> included_files;
  std::string preprocess_error;
  std::vector<int32_t> line_map;
  std::string preprocessed =
      preprocess(source, filename, included_files, preprocess_error, line_map);
  if (!preprocess_error.empty()) {
    result.errors.push_back({.message = preprocess_error,
                             .file = filename,
                             .line = 0,
                             .column = 0});
    return result;
  }

  // Step 1: Tokenize
  const auto source_line = [&line_map](const int32_t line) {
    const size_t index = static_cast<size_t>(line) - 1;
    return index < line_map.size() ? line_map[index]
           : line_map.empty()      ? line
                                   : line_map.back();
  };

  lexer_result lex_result = tokenize(preprocessed);
  if (!lex_result.success) {
    result.errors.push_back({.message = lex_result.error,
                             .file = filename,
                             .line = source_line(lex_result.error_line),
                             .column = lex_result.error_column});
    return result;
  }

  for (token &tok : lex_result.tokens) {
    tok.line = source_line(tok.line);
  }

  // Step 2: Parse
  const parse_result parse_res = parse(lex_result.tokens);
  if (!parse_res.success) {
    result.errors.push_back({.message = parse_res.error,
                             .file = filename,
                             .line = parse_res.error_line,
                             .column = parse_res.error_column});
    return result;
  }

  std::string addcommand_error;
  if (!append_generated_addcommand_dispatch(parse_res.root, filename,
                                            addcommand_error)) {
    result.errors.push_back({.message = addcommand_error,
                             .file = filename,
                             .line = 0,
                             .column = 0});
    return result;
  }

  // Step 3: Emit bytecode
  emitter_result emit_result = emit(inst, parse_res.root, filename);
  if (!emit_result.success) {
    result.errors.push_back({.message = emit_result.error,
                             .file = filename,
                             .line = emit_result.error_line,
                             .column = emit_result.error_column});
    return result;
  }

  result.success = true;
  result.bytecode = std::move(emit_result.data);
  result.gdb = std::move(emit_result.gdb);
  for (const gsc::hash_name_pair &hn : emit_result.hash_names) {
    result.hash_names.push_back({.hash = hn.hash,
                                 .name = hn.name,
                                 .line = hn.line,
                                 .params = hn.params});
  }
  result.replacefuncs = std::move(emit_result.replacefuncs);
  return result;
}

compile_result compile(game::scr::scriptInstance_t inst,
                       const std::string &source, const std::string &filename) {
  // Scripts are compiled in parallel, where an error that escapes would close
  // the game
  try {
    return compile_script(inst, source, filename);
  } catch (const std::exception &e) {
    compile_result result{};
    result.errors.push_back(
        {.message = std::string("Internal compiler error: ") + e.what(),
         .file = filename,
         .line = 0,
         .column = 0});
    return result;
  }
}
} // namespace compiler
} // namespace gsc
