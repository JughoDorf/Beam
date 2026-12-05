#pragma once

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include <Simple-Web-Server/utility.hpp>

namespace beam::http {
  struct View {
    const char *data;
    std::size_t len;

    std::string copy() const { return std::string(data, len); }
  };

  struct Header {
    View name;
    View value;
  };

  enum class Body : std::uint8_t { empty, fixed, chunked };

  struct Head {
    View method;
    View path;
    View query;
    std::uint64_t length;
    std::uint8_t version;
    Body body;
  };

  extern "C" bool beam_http_request_parse(
    const char *data, std::size_t len, void *context,
    bool (*output)(void *, const Head &, const Header *, std::size_t) noexcept
  );

  extern "C" bool beam_http_query_parse(
    const char *data, std::size_t len, void *context,
    bool (*output)(void *, const Header &) noexcept
  );

  extern "C" bool beam_http_response_head(
    const char *status, std::size_t status_len, std::uint64_t length, bool close,
    const Header *fields, std::size_t count, void *context,
    bool (*output)(void *, const char *, std::size_t) noexcept
  );

  inline void write_response_head(
    std::ostream &stream, std::string_view status, std::uint64_t length, bool close,
    const SimpleWeb::CaseInsensitiveMultimap &headers
  ) {
    std::vector<Header> fields;
    fields.reserve(headers.size());
    for (const auto &[name, value] : headers) {
      fields.push_back({{name.data(), name.size()}, {value.data(), value.size()}});
    }
    const bool written = beam_http_response_head(status.data(), status.size(), length, close,
      fields.data(), fields.size(), &stream, [](void *context, const char *data, std::size_t size) noexcept {
        try {
          return bool(static_cast<std::ostream *>(context)->write(data, size));
        } catch (...) {
          return false;
        }
      });
    if (!written) {
      stream.setstate(std::ios::badbit);
    }
  }

  inline SimpleWeb::CaseInsensitiveMultimap parse_query(const std::string &query) noexcept {
    SimpleWeb::CaseInsensitiveMultimap fields;
    const bool parsed = beam_http_query_parse(query.data(), query.size(), &fields,
      [](void *context, const Header &field) noexcept {
        try {
          static_cast<SimpleWeb::CaseInsensitiveMultimap *>(context)->emplace(field.name.copy(), field.value.copy());
          return true;
        } catch (...) {
          return false;
        }
      });
    return parsed ? std::move(fields) : SimpleWeb::CaseInsensitiveMultimap {};
  }

  struct Framing {
    Body body;
    std::uint64_t length;
  };

  struct ChunkDecoder;
  enum class ChunkState : std::uint8_t { more, data, done, invalid, too_large };

  struct ChunkStep {
    std::size_t consumed;
    std::size_t data_offset;
    std::size_t data_len;
    ChunkState state;
  };

  extern "C" ChunkDecoder *beam_http_chunks_open();
  extern "C" void beam_http_chunks_close(ChunkDecoder *decoder);
  extern "C" void beam_http_chunks_step(
    ChunkDecoder *decoder, const char *data, std::size_t len,
    std::size_t remaining_body, ChunkStep *step
  );

  inline std::optional<Framing> parse_head(
    const char *data, std::size_t size, std::string &method, std::string &path,
    std::string &query, std::string &version, SimpleWeb::CaseInsensitiveMultimap &headers
  ) {
    struct Result {
      std::string &method;
      std::string &path;
      std::string &query;
      std::string &version;
      SimpleWeb::CaseInsensitiveMultimap &headers;
      Framing framing {};
    } result {method, path, query, version, headers};
    const bool parsed = beam_http_request_parse(data, size, &result, [](void *context, const Head &head,
      const Header *fields, std::size_t count) noexcept {
      auto &result = *static_cast<Result *>(context);
      try {
        result.method.assign(head.method.data, head.method.len);
        result.path.assign(head.path.data, head.path.len);
        result.query.assign(head.query.data, head.query.len);
        result.version = head.version == 0 ? "1.0" : "1.1";
        result.headers.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
          const auto &field = fields[index];
          result.headers.emplace(field.name.copy(), field.value.copy());
        }
        result.framing = {head.body, head.length};
        return true;
      } catch (...) {
        return false;
      }
    });
    return parsed ? std::optional {result.framing} : std::nullopt;
  }
}  // namespace beam::http
