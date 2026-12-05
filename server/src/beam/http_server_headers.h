#pragma once

#include "http_routes_rust.h"

// Load the Beam adapter before the vendor HTTPS header. They share the HTTP
// header guard, so HTTPS and its plain HTTP sibling use the same server type.
#ifdef BEAM_HTTP_SERVER_HEADER
  #include BEAM_HTTP_SERVER_HEADER
#endif
#include <Simple-Web-Server/server_https.hpp>
