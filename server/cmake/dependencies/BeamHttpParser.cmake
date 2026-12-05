# Generate an adapter over the pinned Simple-Web-Server submodule. Keep its
# asynchronous I/O and request objects while replacing its parser and routing.
set(beam_http_upstream "${CMAKE_SOURCE_DIR}/third-party/Simple-Web-Server/server_http.hpp")
set(beam_http_generated "${CMAKE_CURRENT_BINARY_DIR}/beam-http/server_http.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${beam_http_upstream}")
file(READ "${beam_http_upstream}" beam_http_source)
string(REPLACE "\r\n" "\n" beam_http_source "${beam_http_source}")

function(beam_http_replace before after)
    string(FIND "${beam_http_source}" "${before}" position)
    if(position LESS 0)
        message(FATAL_ERROR "Simple-Web-Server changed its HTTP parser interface")
    endif()
    string(REPLACE "${before}" "${after}" beam_http_source "${beam_http_source}")
    set(beam_http_source "${beam_http_source}" PARENT_SCOPE)
endfunction()

foreach(header asio_compatibility.hpp mutex.hpp)
    beam_http_replace("#include \"${header}\"" "#include <Simple-Web-Server/${header}>")
endforeach()
beam_http_replace([=[#include "utility.hpp"]=] [=[#include <Simple-Web-Server/utility.hpp>
#include "src/beam/http_request_rust.h"
#include "src/beam/http_routes_rust.h"]=])

beam_http_replace([=[    /// Use this container to add resources for specific request paths depending on the given regex and method.
    /// Warning: do not add or remove resources after start() is called
    std::map<regex_orderable, std::map<std::string, std::function<void(std::shared_ptr<typename ServerBase<socket_type>::Response>, std::shared_ptr<typename ServerBase<socket_type>::Request>)>>> resource;

    /// If the request path does not match a resource regex, this function is called.
    std::map<std::string, std::function<void(std::shared_ptr<typename ServerBase<socket_type>::Response>, std::shared_ptr<typename ServerBase<socket_type>::Request>)>> default_resource;]=]
    [=[    ::beam::http::Routes<Response, Request> routes;]=])

beam_http_replace([=[      // Find path- and method-match, and call write
      for(auto &regex_method : resource) {
        auto it = regex_method.second.find(session->request->method);
        if(it != regex_method.second.end()) {
          regex::smatch sm_res;
          if(regex::regex_match(session->request->path, sm_res, regex_method.first)) {
            session->request->path_match = std::move(sm_res);
            write(session, it->second);
            return;
          }
        }
      }
      auto it = default_resource.find(session->request->method);
      if(it != default_resource.end())
        write(session, it->second);]=]
    [=[      if(auto *handler = routes.find(session->request->method, session->request->path))
        write(session, *handler);]=])

beam_http_replace([=[return SimpleWeb::QueryString::parse(query_string);]=]
    [=[return ::beam::http::parse_query(query_string);]=])

beam_http_replace([=[      template <typename size_type>
      void write_header(const CaseInsensitiveMultimap &header, size_type size) {
        bool content_length_written = false;
        bool chunked_transfer_encoding = false;
        bool event_stream = false;
        for(auto &field : header) {
          if(!content_length_written && case_insensitive_equal(field.first, "content-length"))
            content_length_written = true;
          else if(!chunked_transfer_encoding && case_insensitive_equal(field.first, "transfer-encoding") && case_insensitive_equal(field.second, "chunked"))
            chunked_transfer_encoding = true;
          else if(!event_stream && case_insensitive_equal(field.first, "content-type") && case_insensitive_equal(field.second, "text/event-stream"))
            event_stream = true;

          *this << field.first << ": " << field.second << "\r\n";
        }
        if(!content_length_written && !chunked_transfer_encoding && !event_stream && !close_connection_after_response)
          *this << "Content-Length: " << size << "\r\n\r\n";
        else
          *this << "\r\n";
      }]=]
    [=[      void write_header(StatusCode status, const CaseInsensitiveMultimap &header, std::uint64_t size) {
        ::beam::http::write_response_head(*this, SimpleWeb::status_code(status), size,
                                          close_connection_after_response, header);
      }]=])

beam_http_replace([=[        *this << "HTTP/1.1 " << SimpleWeb::status_code(status_code) << "\r\n";
]=] "")
beam_http_replace([=[write_header(header, 0);]=] [=[write_header(status_code, header, 0);]=])
beam_http_replace([=[write_header(header, content.size());]=] [=[write_header(status_code, header, content.size());]=])
beam_http_replace([=[        auto size = content.tellg();
        content.seekg(0, std::ios::beg);
        write_header(header, size);
        if(size)]=]
    [=[        const auto size = static_cast<std::streamoff>(content.tellg());
        content.seekg(0, std::ios::beg);
        write_header(status_code, header, size > 0 ? static_cast<std::uint64_t>(size) : 0);
        if(size > 0)]=])

beam_http_replace([=[          std::istream istream(session->request->streambuf.get());
          if(!RequestMessage::parse(istream, session->request->method, session->request->path,
                                    session->request->query_string, session->request->http_version, session->request->header)) {]=]
    [=[          auto &request = *session->request;
          const auto buffer = *asio::buffer_sequence_begin(request.streambuf->data());
          const auto framing = ::beam::http::parse_head(static_cast<const char *>(buffer.data()), bytes_transferred,
                                                       request.method, request.path, request.query_string,
                                                       request.http_version, request.header);
          if(!framing) {]=])

beam_http_replace([=[          // If content, read that as well
          auto header_it = session->request->header.find("Content-Length");
          if(header_it != session->request->header.end()) {
            unsigned long long content_length = 0;
            try {
              content_length = std::stoull(header_it->second);
            }
            catch(const std::exception &) {
              if(this->on_error)
                this->on_error(session->request, make_error_code::make_error_code(errc::protocol_error));
              return;
            }]=]
    [=[          request.streambuf->consume(bytes_transferred);
          if(framing->body == ::beam::http::Body::fixed) {
            const auto content_length = framing->length;]=])

beam_http_replace([=[          else if((header_it = session->request->header.find("Transfer-Encoding")) != session->request->header.end() && header_it->second == "chunked") {
            // Expect hex number to not exceed 16 bytes (64-bit number), but take into account previous additional read bytes
            auto chunk_size_streambuf = std::make_shared<asio::streambuf>(std::max<std::size_t>(16 + 2, session->request->streambuf->size()));

            // Move leftover bytes
            auto &source = *session->request->streambuf;
            auto &target = *chunk_size_streambuf;
            target.commit(asio::buffer_copy(target.prepare(source.size()), source.data()));
            source.consume(source.size());

            this->read_chunked_transfer_encoded(session, chunk_size_streambuf);
          }]=]
    [=[          else if(framing->body == ::beam::http::Body::chunked) {
            auto decoder = std::shared_ptr<::beam::http::ChunkDecoder>(
              ::beam::http::beam_http_chunks_open(), ::beam::http::beam_http_chunks_close);
            this->read_beam_chunks(session, decoder);
          }]=])

set(beam_http_chunk_reader "${CMAKE_SOURCE_DIR}/src/beam/http_chunks_rust.inl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${beam_http_chunk_reader}")
string(FIND "${beam_http_source}" "    void read_chunked_transfer_encoded(" beam_http_chunk_start)
string(FIND "${beam_http_source}" "    void find_resource(" beam_http_chunk_end)
if(beam_http_chunk_start LESS 0 OR beam_http_chunk_end LESS beam_http_chunk_start)
    message(FATAL_ERROR "Simple-Web-Server changed its chunk reader interface")
endif()
string(SUBSTRING "${beam_http_source}" 0 ${beam_http_chunk_start} beam_http_before_chunks)
string(SUBSTRING "${beam_http_source}" ${beam_http_chunk_end} -1 beam_http_after_chunks)
file(READ "${beam_http_chunk_reader}" beam_http_chunks)
set(beam_http_source "${beam_http_before_chunks}${beam_http_chunks}\n${beam_http_after_chunks}")

file(CONFIGURE OUTPUT "${beam_http_generated}" CONTENT "${beam_http_source}" @ONLY)
set_property(SOURCE
    src/main.cpp src/config.cpp src/nvhttp.cpp src/confighttp.cpp src/httpcommon.cpp
    src/upnp.cpp src/rtsp.cpp src/platform/windows/publish.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS "BEAM_HTTP_SERVER_HEADER=\"${beam_http_generated}\"")
