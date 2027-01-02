#pragma once

#include <string>

namespace utils {
class binary_resource {
public:
  binary_resource(int id, std::string file);

  // The file has the resource's content, and keeps it while the process runs
  std::string get_extracted_file();
  const std::string &get_data() const;

private:
  std::string resource_;
  std::string filename_;
  std::string path_;
};
} // namespace utils
