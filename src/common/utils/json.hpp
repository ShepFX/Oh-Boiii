#pragma once

// RapidJSON has to be set up the same way everywhere it is used, so include
// this rather than its own headers
#include <stdexcept>

#define RAPIDJSON_NOEXCEPT
#define RAPIDJSON_ASSERT(cond)                                                 \
  if (cond)                                                                    \
    ;                                                                          \
  else                                                                         \
    throw std::runtime_error("rapidjson assert fail");

#include <rapidjson/document.h>     // IWYU pragma: export
#include <rapidjson/prettywriter.h> // IWYU pragma: export
#include <rapidjson/stringbuffer.h> // IWYU pragma: export
#include <rapidjson/writer.h>       // IWYU pragma: export
