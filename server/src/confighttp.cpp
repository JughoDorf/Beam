/**
 * @file src/confighttp.cpp
 * @brief Definitions for the Web UI Config HTTPS server.
 *
 * @todo Authentication, better handling of routes common to nvhttp, cleanup
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

// standard includes
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <numeric>
#include <algorithm>

// lib includes
#include <boost/algorithm/string.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>
#include <Simple-Web-Server/crypto.hpp>

// local includes
#include "config.h"
#include "confighttp.h"
#include "crypto.h"
#include "display_device.h"
#include "file_handler.h"
#include "globals.h"
#include "httpcommon.h"
#ifdef BEAM_RUST_HOST
  #include "src/beam/app_config_rust.h"
  #include "src/beam/http_listener.h"
  #include "src/beam/web_session_rust.h"
#endif
#include "logging.h"
#include "network.h"
#include "nvhttp.h"
#include "platform/common.h"
#include "process.h"
#include "utility.h"
#include "uuid.h"
#include "src/beam/displays.h"
#include "src/beam/users.h"
#include "src/beam/internet.h"
#include "upnp.h"
#include "src/beam/easytier.h"
#include "src/beam/audio_exclusion.h"
#include "src/beam/log_tail.h"
#ifdef BEAM_RUST_HOST
  #include "src/beam/auto_tune.h"
  #include "src/beam/auto_config.h"
  #include "video.h"
#endif
#include "src/beam/version.h"

#ifdef _WIN32
  #include "platform/windows/utils.h"
  #include "platform/windows/process_audio.h"
  #include "platform/windows/routed_audio.h"
#endif

using namespace std::literals;

namespace confighttp {
  namespace fs = std::filesystem;

#ifdef BEAM_RUST_HOST
  using https_server_t = beam::web::HttpsServer<>;
  using https_socket_t = beam::web::HttpsSocket;
#else
  using https_server_t = SimpleWeb::Server<SimpleWeb::HTTPS>;
  using https_socket_t = SimpleWeb::HTTPS;
#endif
  using args_t = SimpleWeb::CaseInsensitiveMultimap;
  using resp_https_t = std::shared_ptr<typename SimpleWeb::ServerBase<https_socket_t>::Response>;
  using req_https_t = std::shared_ptr<typename SimpleWeb::ServerBase<https_socket_t>::Request>;

  // Keep the base enum for client operations.
  enum class op_e {
    ADD,    ///< Add client
    REMOVE  ///< Remove client
  };

#ifndef BEAM_RUST_HOST
  std::string sessionCookie;
  static std::chrono::time_point<std::chrono::steady_clock> cookie_creation_time;
#endif

  bool password_matches(const std::string &password) {
#ifdef BEAM_RUST_HOST
    return beam_web_password_matches(password.data(), password.size(),
      config::sunshine.salt.data(), config::sunshine.salt.size(),
      config::sunshine.password.data(), config::sunshine.password.size());
#else
    return util::hex(crypto::hash(password + config::sunshine.salt)).to_string() == config::sunshine.password;
#endif
  }

  /**
   * @brief Log the request details.
   * @param request The HTTP request object.
   */
  void print_req(const req_https_t &request) {
    BOOST_LOG(debug) << "METHOD :: "sv << request->method;
    BOOST_LOG(debug) << "DESTINATION :: "sv << request->path;
    for (auto &[name, val] : request->header) {
      BOOST_LOG(debug) << name << " -- " << (boost::iequals(name, "Authorization") || boost::iequals(name, "Cookie") ? "CREDENTIALS REDACTED" : val);
    }
    BOOST_LOG(debug) << " [--] "sv;
    for (auto &[name, val] : request->parse_query_string()) {
      BOOST_LOG(debug) << name << " -- " << val;
    }
    BOOST_LOG(debug) << " [--] "sv;
  }

  void send_json(resp_https_t response, SimpleWeb::string_view json) {
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(json, headers);
  }

  void send_response(resp_https_t response, const nlohmann::json &output_tree) {
    send_json(response, output_tree.dump());
  }

  /**
   * @brief Send a 401 Unauthorized response.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void send_unauthorized(resp_https_t response, req_https_t request) {
    auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    BOOST_LOG(info) << "Web UI: ["sv << address << "] -- not authorized"sv;
    constexpr SimpleWeb::StatusCode code = SimpleWeb::StatusCode::client_error_unauthorized;
    nlohmann::json tree;
    tree["status_code"] = code;
    tree["status"] = false;
    tree["error"] = "Unauthorized";
    const SimpleWeb::CaseInsensitiveMultimap headers {
      {"Content-Type", "application/json"},
      {"X-Frame-Options", "DENY"},
      {"Content-Security-Policy", "frame-ancestors 'none';"}
    };
    response->write(code, tree.dump(), headers);
  }

  /**
   * @brief Send a redirect response.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param path The path to redirect to.
   */
  void send_redirect(resp_https_t response, req_https_t request, const char *path) {
    auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    BOOST_LOG(info) << "Web UI: ["sv << address << "] -- redirecting"sv;
    const SimpleWeb::CaseInsensitiveMultimap headers {
      {"Location", path},
      {"X-Frame-Options", "DENY"},
      {"Content-Security-Policy", "frame-ancestors 'none';"}
    };
    response->write(SimpleWeb::StatusCode::redirection_temporary_redirect, headers);
  }

#ifndef BEAM_RUST_HOST
  /**
   * @brief Retrieve the value of a key from a cookie string.
   * @param cookieString The cookie header string.
   * @param key The key to search.
   * @return The value if found, empty string otherwise.
   */
  std::string getCookieValue(const std::string& cookieString, const std::string& key) {
    std::string keyWithEqual = key + "=";
    std::size_t startPos = cookieString.find(keyWithEqual);
    if (startPos == std::string::npos)
      return "";
    startPos += keyWithEqual.length();
    std::size_t endPos = cookieString.find(";", startPos);
    if (endPos == std::string::npos)
      return cookieString.substr(startPos);
    return cookieString.substr(startPos, endPos - startPos);
  }
#endif

  /**
   * @brief Check if the IP origin is allowed.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @return True if allowed, false otherwise.
   */
  bool checkIPOrigin(resp_https_t response, req_https_t request) {
    auto address = net::addr_to_normalized_string(request->remote_endpoint().address());
    auto ip_type = net::from_address(address);
    if (ip_type > http::origin_web_ui_allowed) {
      BOOST_LOG(info) << "Web UI: ["sv << address << "] -- denied"sv;
      response->write(SimpleWeb::StatusCode::client_error_forbidden);
      return false;
    }
    return true;
  }

  /**
   * @brief Authenticate the request.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param needsRedirect Whether to redirect on failure.
   * @return True if authenticated, false otherwise.
   *
   * This function uses session cookies (if set) and ensures they have not expired.
   */
  bool authenticate(resp_https_t response, req_https_t request, bool needsRedirect = false) {
    if (!checkIPOrigin(response, request))
      return false;
    // If credentials not set, redirect to welcome.
    if (config::sunshine.username.empty()) {
      send_redirect(response, request, "/welcome");
      return false;
    }
    // Guard: on failure, redirect if requested.
    auto fg = util::fail_guard([&]() {
      if (needsRedirect) {
        std::string redir_path = "/login?redir=.";
        redir_path += request->path;
        send_redirect(response, request, redir_path.c_str());
      } else {
        send_unauthorized(response, request);
      }
    });
#ifdef BEAM_RUST_HOST
    const auto cookies = request->header.find("cookie");
    if (cookies == request->header.end() || !beam_web_session_matches(
        cookies->second.data(), cookies->second.size(),
        config::sunshine.salt.data(), config::sunshine.salt.size())) {
      return false;
    }
#else
    if (sessionCookie.empty())
      return false;
    // Check for expiry
    if (std::chrono::steady_clock::now() - cookie_creation_time > SESSION_EXPIRE_DURATION) {
      sessionCookie.clear();
      return false;
    }
    auto cookies = request->header.find("cookie");
    if (cookies == request->header.end())
      return false;
    auto authCookie = getCookieValue(cookies->second, "auth");
    if (authCookie.empty() ||
        util::hex(crypto::hash(authCookie + config::sunshine.salt)).to_string() != sessionCookie)
      return false;
#endif
    fg.disable();
    return true;
  }

  /**
   * @brief Send a 404 Not Found response.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void not_found(resp_https_t response, [[maybe_unused]] req_https_t request) {
    constexpr SimpleWeb::StatusCode code = SimpleWeb::StatusCode::client_error_not_found;
    nlohmann::json tree;
    tree["status_code"] = static_cast<int>(code);
    tree["error"] = "Not Found";
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");

    response->write(code, tree.dump(), headers);
  }

  /**
   * @brief Send a 400 Bad Request response.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param error_message The error message.
   */
  void bad_request(resp_https_t response, [[maybe_unused]] req_https_t request, const std::string &error_message = "Bad Request") {
    constexpr SimpleWeb::StatusCode code = SimpleWeb::StatusCode::client_error_bad_request;
    nlohmann::json tree;
    tree["status_code"] = static_cast<int>(code);
    tree["status"] = false;
    tree["error"] = error_message;
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "application/json");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");

    response->write(code, tree.dump(), headers);
  }


  /**
   * @brief Validate the request content type and send bad request when mismatch.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * @param contentType The required content type.
   */
  bool validateContentType(resp_https_t response, req_https_t request, const std::string_view& contentType) {
    auto requestContentType = request->header.find("content-type");
    if (requestContentType == request->header.end()) {
      bad_request(response, request, "Content type not provided");
      return false;
    }

    // Extract the media type part before any parameters (e.g., charset)
    std::string actualContentType = requestContentType->second;
    size_t semicolonPos = actualContentType.find(';');
    if (semicolonPos != std::string::npos) {
      actualContentType = actualContentType.substr(0, semicolonPos);
    }

    // Trim whitespace and convert to lowercase for case-insensitive comparison
    boost::algorithm::trim(actualContentType);
    boost::algorithm::to_lower(actualContentType);

    std::string expectedContentType(contentType);
    boost::algorithm::to_lower(expectedContentType);

    if (actualContentType != expectedContentType) {
      bad_request(response, request, "Content type mismatch");
      return false;
    }
    return true;

    return true;
  }

  /**
   * @brief Get the index page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getIndexPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }

    print_req(request);

    std::string content = file_handler::read_file(WEB_DIR "index.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(content, headers);
  }

  /**
   * @brief Get the PIN page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getPinPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }

    print_req(request);

    response->write(SimpleWeb::StatusCode::redirection_found, "", {{"Location", "/users#pin"}});
  }

  /**
   * @brief Get the apps page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getAppsPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }

    print_req(request);

    std::string content = file_handler::read_file(WEB_DIR "apps.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    headers.emplace("Access-Control-Allow-Origin", "https://images.igdb.com/");
    response->write(content, headers);
  }

  /**
   * @brief Get the clients page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getClientsPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }

    print_req(request);

    std::string content = file_handler::read_file(WEB_DIR "clients.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(content, headers);
  }

  /**
   * @brief Get the configuration page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getConfigPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }

    print_req(request);

    std::string content = file_handler::read_file(WEB_DIR "config.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(content, headers);
  }

  /**
   * @brief Get the password page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getPasswordPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }

    print_req(request);

    std::string content = file_handler::read_file(WEB_DIR "password.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(content, headers);
  }

  /**
   * @brief Get the login page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @todo Combine this function with getWelcomePage if appropriate.
   */
  void getLoginPage(resp_https_t response, req_https_t request) {
    if (!checkIPOrigin(response, request)) {
      return;
    }

    if (config::sunshine.username.empty()) {
      send_redirect(response, request, "/welcome");
      return;
    }

    std::string content = file_handler::read_file(WEB_DIR "login.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(content, headers);
  }

  /**
   * @brief Get the welcome page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getWelcomePage(resp_https_t response, req_https_t request) {
    print_req(request);

    if (!config::sunshine.username.empty()) {
      send_redirect(response, request, "/");
      return;
    }

    std::string content = file_handler::read_file(WEB_DIR "welcome.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(content, headers);
  }

  /**
   * @brief Get the troubleshooting page.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getTroubleshootingPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }

    print_req(request);

    std::string content = file_handler::read_file(WEB_DIR "troubleshooting.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(content, headers);
  }

  /**
   * @brief Get the favicon image.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getFaviconImage(resp_https_t response, req_https_t request) {
    print_req(request);

    std::ifstream in(WEB_DIR "images/beam.ico", std::ios::binary);
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "image/x-icon");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(SimpleWeb::StatusCode::success_ok, in, headers);
  }

  /**
   * @brief Get the Beam logo image.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @todo combine function with getFaviconImage and possibly getNodeModules
   * @todo use mime_types map
   */
  void getBeamLogoImage(resp_https_t response, req_https_t request) {
    print_req(request);

    std::ifstream in(WEB_DIR "images/logo-beam-45.png", std::ios::binary);
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "image/png");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(SimpleWeb::StatusCode::success_ok, in, headers);
  }

  /**
   * @brief Check if a path is a child of another path.
   * @param base The base path.
   * @param query The path to check.
   * @return True if the path is a child of the base path, false otherwise.
   */
  bool isChildPath(fs::path const &base, fs::path const &query) {
    auto relPath = fs::relative(base, query);
    return *(relPath.begin()) != fs::path("..");
  }

  /**
   * @brief Get an asset from the node_modules directory.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getNodeModules(resp_https_t response, req_https_t request) {
    print_req(request);

    fs::path webDirPath(WEB_DIR);
    fs::path nodeModulesPath(webDirPath / "assets");

    // .relative_path is needed to shed any leading slash that might exist in the request path
    auto filePath = fs::weakly_canonical(webDirPath / fs::path(request->path).relative_path());

    // Don't do anything if file does not exist or is outside the assets directory
    if (!isChildPath(filePath, nodeModulesPath)) {
      BOOST_LOG(warning) << "Someone requested a path " << filePath << " that is outside the assets folder";
      bad_request(response, request);
      return;
    }

    if (!fs::exists(filePath)) {
      not_found(response, request);
      return;
    }

    auto relPath = fs::relative(filePath, webDirPath);
    // get the mime type from the file extension mime_types map
    // remove the leading period from the extension
    auto mimeType = mime_types.find(relPath.extension().string().substr(1));
    if (mimeType == mime_types.end()) {
      bad_request(response, request);
      return;
    }
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", mimeType->second);
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    std::ifstream in(filePath.string(), std::ios::binary);
    response->write(SimpleWeb::StatusCode::success_ok, in, headers);
  }

  /**
   * @brief Get the list of available applications.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps| GET| null}
   */
  void getApps(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
  #ifdef BEAM_RUST_HOST
      const nlohmann::json metadata {
        {"current_app", proc::proc.get_running_app_uuid()},
        {"host_uuid", http::unique_id},
        {"host_name", config::nvhttp.sunshine_name}
      };
      send_json(response, beam::app_config::run(config::stream.file_apps, beam::app_config::Operation::read, metadata.dump()));
  #else
      std::string content = file_handler::read_file(config::stream.file_apps.c_str());
      nlohmann::json file_tree = nlohmann::json::parse(content);

      file_tree["current_app"] = proc::proc.get_running_app_uuid();
      file_tree["host_uuid"] = http::unique_id;
      file_tree["host_name"] = config::nvhttp.sunshine_name;

      send_response(response, file_tree);
  #endif
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "GetApps: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

#ifdef BEAM_RUST_HOST
  void mutate_apps(resp_https_t response, req_https_t request, beam::app_config::Operation operation, std::string_view name) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }
    print_req(request);

    try {
      std::stringstream body;
      body << request->content.rdbuf();
      // Rebuild the live catalogue before allowing another web edit to apply.
      static std::mutex catalogue_mutex;
      const std::lock_guard lock(catalogue_mutex);
      beam::app_config::run(config::stream.file_apps, operation, body.str());
      proc::refresh(config::stream.file_apps);
      send_response(response, {{"status", true}});
    } catch (const std::exception &error) {
      BOOST_LOG(warning) << name << ": " << error.what();
      bad_request(response, request, error.what());
    }
  }
#endif

  /**
   * @brief Save an application. To save a new application the UUID must be empty.
   *        To update an existing application, you must provide the current UUID of the application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "name": "Application Name",
   *   "output": "Log Output Path",
   *   "cmd": "Command to run the application",
   *   "exclude-global-prep-cmd": false,
   *   "elevated": false,
   *   "auto-detach": true,
   *   "wait-all": true,
   *   "exit-timeout": 5,
   *   "prep-cmd": [
   *     {
   *       "do": "Command to prepare",
   *       "undo": "Command to undo preparation",
   *       "elevated": false
   *     }
   *   ],
   *   "detached": [
   *     "Detached command"
   *   ],
   *   "image-path": "Full path to the application image. Must be a png file.",
   *   "uuid": "aaaa-bbbb"
   * }
   * @endcode
   *
   * @api_examples{/api/apps| POST| {"name":"Hello, World!","uuid": "aaaa-bbbb"}}
   */
  void saveApp(resp_https_t response, req_https_t request) {
#ifdef BEAM_RUST_HOST
    mutate_apps(response, request, beam::app_config::Operation::save, "SaveApp");
#else
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();

    BOOST_LOG(info) << config::stream.file_apps;
    try {
      // TODO: Input Validation

      // Read the input JSON from the request body.
      nlohmann::json inputTree = nlohmann::json::parse(ss.str());

      // Read the existing apps file.
      std::string content = file_handler::read_file(config::stream.file_apps.c_str());
      nlohmann::json fileTree = nlohmann::json::parse(content);

      // Migrate/merge the new app into the file tree.
      proc::migrate_apps(&fileTree, &inputTree);

      // Write the updated file tree back to disk.
      file_handler::write_file(config::stream.file_apps.c_str(), fileTree.dump(4));
      proc::refresh(config::stream.file_apps);

      // Prepare and send the output response.
      nlohmann::json outputTree;
      outputTree["status"] = true;
      send_response(response, outputTree);
    }
    catch (std::exception &e) {
      BOOST_LOG(warning) << "SaveApp: "sv << e.what();
      bad_request(response, request, e.what());
    }
#endif
  }

  /**
   * @brief Close the currently running application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps/close| POST| null}
   */
  void closeApp(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    proc::proc.terminate();
    nlohmann::json output_tree;
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief Reorder applications.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps/reorder| POST| {"order": ["aaaa-bbbb", "cccc-dddd"]}}
   */
  void reorderApps(resp_https_t response, req_https_t request) {
#ifdef BEAM_RUST_HOST
    mutate_apps(response, request, beam::app_config::Operation::reorder, "ReorderApps");
#else
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      std::stringstream ss;
      ss << request->content.rdbuf();

      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      nlohmann::json output_tree;

      // Read the existing apps file.
      std::string content = file_handler::read_file(config::stream.file_apps.c_str());
      nlohmann::json fileTree = nlohmann::json::parse(content);

      // Get the desired order of UUIDs from the request.
      if (!input_tree.contains("order") || !input_tree["order"].is_array()) {
        throw std::runtime_error("Missing or invalid 'order' array in request body");
      }
      const auto& order_uuids_json = input_tree["order"];

      // Get the original apps array from the fileTree.
      // Default to an empty array if "apps" key is missing or if it's present but not an array (after logging an error).
      nlohmann::json original_apps_list = nlohmann::json::array();
      if (fileTree.contains("apps")) {
        if (fileTree["apps"].is_array()) {
          original_apps_list = fileTree["apps"];
        } else {
          // "apps" key exists but is not an array. This is a malformed state.
          BOOST_LOG(error) << "ReorderApps: 'apps' key in apps configuration file ('" << config::stream.file_apps
                           << "') is present but not an array.";
          throw std::runtime_error("'apps' in file is not an array, cannot reorder.");
        }
      } else {
        // "apps" key is missing. Treat as an empty list. Reordering an empty list is valid.
        BOOST_LOG(debug) << "ReorderApps: 'apps' key missing in apps configuration file ('" << config::stream.file_apps
                         << "'). Treating as an empty list for reordering.";
        // original_apps_list is already an empty array, so no specific action needed here.
      }

      nlohmann::json reordered_apps_list = nlohmann::json::array();
      std::vector<bool> item_moved(original_apps_list.size(), false);

      // Phase 1: Place apps according to the 'order' array from the request.
      // Iterate through the desired order of UUIDs.
      for (const auto& uuid_json_value : order_uuids_json) {
        if (!uuid_json_value.is_string()) {
          BOOST_LOG(warning) << "ReorderApps: Encountered a non-string UUID in the 'order' array. Skipping this entry.";
          continue;
        }
        std::string target_uuid = uuid_json_value.get<std::string>();
        bool found_match_for_ordered_uuid = false;

        // Find the first unmoved app in the original list that matches the current target_uuid.
        for (size_t i = 0; i < original_apps_list.size(); ++i) {
          if (item_moved[i]) {
            continue; // This specific app object has already been placed.
          }

          const auto& app_item = original_apps_list[i];
          // Ensure the app item is an object and has a UUID to match against.
          if (app_item.is_object() && app_item.contains("uuid") && app_item["uuid"].is_string()) {
            if (app_item["uuid"].get<std::string>() == target_uuid) {
              reordered_apps_list.push_back(app_item); // Add the found app object to the new list.
              item_moved[i] = true;                    // Mark this specific object as moved.
              found_match_for_ordered_uuid = true;
              break; // Found an app for this UUID, move to the next UUID in the 'order' array.
            }
          }
        }

        if (!found_match_for_ordered_uuid) {
          // This means a UUID specified in the 'order' array was not found in the original_apps_list
          // among the currently available (unmoved) app objects.
          // Per instruction "If the uuid is missing from the original json file, omit it."
          BOOST_LOG(debug) << "ReorderApps: UUID '" << target_uuid << "' from 'order' array not found in available apps list or its matching app was already processed. Omitting.";
        }
      }

      // Phase 2: Append any remaining apps from the original list that were not explicitly ordered.
      // These are app objects that were not marked 'item_moved' in Phase 1.
      for (size_t i = 0; i < original_apps_list.size(); ++i) {
        if (!item_moved[i]) {
          reordered_apps_list.push_back(original_apps_list[i]);
        }
      }

      // Update the fileTree with the new, reordered list of apps.
      fileTree["apps"] = reordered_apps_list;

      // Write the modified fileTree back to the apps configuration file.
      file_handler::write_file(config::stream.file_apps.c_str(), fileTree.dump(4));

      // Notify relevant parts of the system that the apps configuration has changed.
      proc::refresh(config::stream.file_apps);

      output_tree["status"] = true;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "ReorderApps: "sv << e.what();
      bad_request(response, request, e.what());
    }
#endif
  }

  /**
   * @brief Delete an application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/apps/delete | POST| { uuid: 'aaaa-bbbb' }}
   */
  void deleteApp(resp_https_t response, req_https_t request) {
#ifdef BEAM_RUST_HOST
    mutate_apps(response, request, beam::app_config::Operation::remove, "DeleteApp");
#else
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      std::stringstream ss;
      ss << request->content.rdbuf();
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());

      // Check for required uuid field in body
      if (!input_tree.contains("uuid") || !input_tree["uuid"].is_string()) {
        bad_request(response, request, "Missing or invalid uuid in request body");
        return;
      }
      auto uuid = input_tree["uuid"].get<std::string>();

      // Read the apps file into a nlohmann::json object.
      std::string content = file_handler::read_file(config::stream.file_apps.c_str());
      nlohmann::json fileTree = nlohmann::json::parse(content);

      // Remove any app with the matching uuid directly from the "apps" array.
      if (fileTree.contains("apps") && fileTree["apps"].is_array()) {
        auto& apps = fileTree["apps"];
        apps.erase(
          std::remove_if(apps.begin(), apps.end(), [&uuid](const nlohmann::json& app) {
            return app.value("uuid", "") == uuid;
          }),
          apps.end()
        );
      }

      // Write the updated JSON back to the file.
      file_handler::write_file(config::stream.file_apps.c_str(), fileTree.dump(4));
      proc::refresh(config::stream.file_apps);

      // Prepare and send the response.
      nlohmann::json outputTree;
      outputTree["status"] = true;
      send_response(response, outputTree);
    }
    catch (std::exception &e) {
      BOOST_LOG(warning) << "DeleteApp: "sv << e.what();
      bad_request(response, request, e.what());
    }
#endif
  }

  /**
   * @brief Get the list of paired clients.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/clients/list| GET| null}
   */
  void getClients(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json named_certs = nvhttp::get_all_clients();
    nlohmann::json output_tree;
    output_tree["named_certs"] = named_certs;
#ifdef _WIN32
    output_tree["platform"] = "windows";
#endif
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief Update client information.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The body for the POST request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "uuid": "<uuid>",
   *   "name": "<Friendly Name>",
   *   "display_mode": "1920x1080x59.94",
   *   "do": [ { "cmd": "<command>", "elevated": false }, ... ],
   *   "undo": [ { "cmd": "<command>", "elevated": false }, ... ],
   *   "perm": <uint32_t>
   * }
   * @endcode
   */

#ifdef BEAM_RUST_HOST
  /** @brief Recommend startup settings using the last successful encoder probe. */
  void getBeamAutoTune(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) return;
    const auto caps = video::encoder_capabilities();
    using beam::encoder_capabilities::backend_e;
    const char *encoder = nullptr;
    switch (caps.backend) {
      case backend_e::software: encoder = "software"; break;
      case backend_e::nvenc: encoder = "nvenc"; break;
      case backend_e::quicksync: encoder = "quicksync"; break;
      case backend_e::amf: encoder = "amf"; break;
      case backend_e::hardware: encoder = "hardware"; break;
      case backend_e::unknown: break;
    }
    nlohmann::json codecs = nlohmann::json::array();
    if (encoder != nullptr) {
      codecs.push_back("H.264");
      if (caps.hevc_mode >= 2) codecs.push_back("HEVC");
      if (caps.av1_mode >= 2) codecs.push_back("AV1");
    }
    const auto software = caps.backend == backend_e::software;
    const auto profiles = beam_auto_tune_profiles(software, config::video.max_bitrate);
    const auto can_limit_fps = config::video.limit_framerate && config::video.minimum_fps_target == 0.0;
    const auto profile_json = [](const beam::auto_tune::profile_t &profile) -> nlohmann::json {
      return {
        {"width", profile.width}, {"height", profile.height},
        {"fps", profile.fps}, {"bitrate_mbps", std::max(1, profile.budget_kbps / 1000)},
      };
    };
    send_response(response, {
      {"status", true},
      {"platform", SUNSHINE_PLATFORM},
      {"logical_processors", profiles.cpu.logical},
      {"physical_cores", profiles.cpu.physical ? nlohmann::json(profiles.cpu.physical) : nlohmann::json(nullptr)},
      {"encoder", encoder ? nlohmann::json(encoder) : nlohmann::json(nullptr)},
      {"codec_modes", std::move(codecs)},
      {"active", config::video.beam_auto_tune && software && can_limit_fps},
      {"cpu_limit_available", can_limit_fps},
      {"software_fps_720p", profiles.software_fps_720p},
      {"software_fps_1080p", profiles.software_fps_1080p},
      {"bitrate_limit_kbps", std::max(0, config::video.max_bitrate)},
      {"auto_config", beam::auto_config::details()},
      {"profiles", encoder ? nlohmann::json{
          {"balanced", profile_json(profiles.balanced)}, {"weak_link", profile_json(profiles.weak_link)}
        } : nlohmann::json(nullptr)},
    });
  }

  void runBeamAutoTune(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) return;
    try {
      auto result = beam::auto_config::prepare();
      result["status"] = result.at("state") == "pending";
      send_response(response, result);
    } catch (const std::exception &error) {
      BOOST_LOG(warning) << "Beam Auto-Config: " << error.what();
      send_response(response, {{"status", false}, {"state", "rolled_back"},
        {"message", "Не удалось подготовить профиль. Действующие настройки сохранены."}});
    }
  }
  void restartBeamAutoTune(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) return;
    try {
      if (beam::auto_config::ready_to_restart()) {
        send_response(response, {{"status", true}});
        platf::restart();
        return;
      }
    } catch (const std::exception &error) {
      BOOST_LOG(warning) << "Beam Auto-Config restart: " << error.what();
    }
    send_response(response, {{"status", false}, {"message", "Перезапуск отложен. Проверьте активные сеансы и ручные настройки."}});
  }
#endif

  /**
   * @brief Show the Beam display inventory and virtual display settings.
   * @details Enumeration never changes the host display topology.
   * @api_examples{/api/beam/screens| GET| null}
   */
  void getBeamScreens(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }
    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["displays"] = nlohmann::json::array();
    for (const auto &display : beam::displays::list()) {
      output_tree["displays"].push_back({
        {"id", display.id}, {"name", display.name}, {"number", display.number},
        {"width", display.width}, {"height", display.height}, {"refresh", display.refresh},
        {"x", display.x}, {"y", display.y}, {"primary", display.primary},
        {"capture_name", display.capture_name},
      });
    }
    int driver_status = -1;
#ifdef _WIN32
    driver_status = static_cast<int>(VDISPLAY::ensureDriver());
#endif
    const std::map<int, std::string> status_names {
      {0, "Готов"}, {1, "Проверяется"}, {-1, "Не установлен или отключён"},
      {-2, "Несовместимая версия драйвера"}, {-3, "Драйвер не отвечает"},
    };
    const auto status_name = status_names.find(driver_status);
    output_tree["virtual"] = {
      {"ready", driver_status == 0}, {"status", driver_status},
      {"status_text", status_name == status_names.end() ? "Не готов" : status_name->second},
      {"active", proc::proc.virtual_display},
    };
    output_tree["active_display"] = proc::capture_display_name();
    const auto vars = config::parse_config(file_handler::read_file(config::sunshine.config_file.c_str()));
    const auto setting = [&](const std::string &key, const std::string &fallback) {
      const auto found = vars.find(key);
      return found == vars.end() || found->second.find_first_not_of(" \t\r\n") == std::string::npos ? fallback : found->second;
    };
    const auto enabled = [&](const std::string &key, bool fallback = false) {
      const auto value = setting(key, fallback ? "enabled" : "disabled");
      return value == "enabled" || value == "true" || value == "1";
    };
    output_tree["settings"] = {
      {"fallback_mode", setting("fallback_mode", "1920x1080x60")},
      {"headless_mode", enabled("headless_mode")},
      {"isolated_virtual_display_option", enabled("isolated_virtual_display_option")},
      {"virtual_display_primary", enabled("virtual_display_primary", true)},
      {"virtual_display_only", enabled("virtual_display_only")},
      {"dd_configuration_option", setting("dd_configuration_option", "disabled")},
      {"dd_resolution_option", setting("dd_resolution_option", "auto")},
      {"dd_refresh_rate_option", setting("dd_refresh_rate_option", "auto")},
      {"dd_manual_resolution", setting("dd_manual_resolution", "").empty() ? "1920x1080" : setting("dd_manual_resolution", "")},
      {"dd_manual_refresh_rate", setting("dd_manual_refresh_rate", "").empty() ? "60" : setting("dd_manual_refresh_rate", "")},
      {"dd_config_revert_on_disconnect", enabled("dd_config_revert_on_disconnect")},
    };
    send_response(response, output_tree);
  }

  /**
   * @brief Persist only the virtual display settings, preserving unrelated configuration.
   * @details Settings are applied at the next server restart, never during this request.
   * @api_examples{/api/beam/screens| POST| {"fallback_mode":"1920x1080x60","headless_mode":false,"isolated_virtual_display_option":false}}
   */
  void saveBeamScreens(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }
    try {
      const auto input = nlohmann::json::parse(request->content.string());
      const auto mode = input.at("fallback_mode").get<std::string>();
      int width = 0, height = 0, refresh = 0;
      char first = 0, second = 0;
      std::istringstream parsed(mode);
      parsed >> width >> first >> height >> second >> refresh;
      if (!parsed || first != 'x' || second != 'x' || width < 320 || width > 16384 ||
          height < 200 || height > 16384 || refresh < 1 || refresh > 1000 ||
          mode != std::to_string(width) + "x" + std::to_string(height) + "x" + std::to_string(refresh)) {
        bad_request(response, request, "Недопустимое разрешение или частота виртуального экрана");
        return;
      }
      const bool headless = input.at("headless_mode").get<bool>();
      const bool isolated = input.at("isolated_virtual_display_option").get<bool>();
      auto vars = config::parse_config(file_handler::read_file(config::sunshine.config_file.c_str()));
      // Validate all new values before writing any of the configuration.
      for (const auto &key : {"virtual_display_primary", "virtual_display_only", "dd_config_revert_on_disconnect"}) {
        if (input.contains(key)) vars[key] = input.at(key).get<bool>() ? "enabled" : "disabled";
      }
      const auto enum_setting = [&](const char *key, const std::vector<std::string> &allowed) {
        if (!input.contains(key)) return;
        const auto value = input.at(key).get<std::string>();
        if (std::find(allowed.begin(), allowed.end(), value) == allowed.end()) throw std::invalid_argument("Некорректная настройка экрана");
        vars[key] = value;
      };
      enum_setting("dd_configuration_option", {"disabled", "verify_only", "ensure_active", "ensure_primary", "ensure_only_display"});
      enum_setting("dd_resolution_option", {"disabled", "auto", "manual"});
      enum_setting("dd_refresh_rate_option", {"disabled", "auto", "manual"});
      if (input.contains("dd_manual_resolution")) {
        const auto value = input.at("dd_manual_resolution").get<std::string>();
        std::smatch match;
        if (!std::regex_match(value, match, std::regex("^([0-9]{3,5})x([0-9]{3,5})$")) ||
            std::stoi(match[1]) < 320 || std::stoi(match[1]) > 16384 || std::stoi(match[2]) < 200 || std::stoi(match[2]) > 16384)
          throw std::invalid_argument("Недопустимое разрешение физического экрана");
        vars["dd_manual_resolution"] = value;
      }
      if (input.contains("dd_manual_refresh_rate")) {
        const auto value = input.at("dd_manual_refresh_rate").get<std::string>();
        if (!std::regex_match(value, std::regex("^[0-9]{1,4}(\\.[0-9]{1,3})?$")) || std::stod(value) < 1 || std::stod(value) > 1000)
          throw std::invalid_argument("Недопустимая частота физического экрана");
        vars["dd_manual_refresh_rate"] = value;
      }
      vars["fallback_mode"] = mode;
      vars["headless_mode"] = headless ? "enabled" : "disabled";
      vars["isolated_virtual_display_option"] = isolated ? "enabled" : "disabled";
      std::ostringstream contents;
      for (const auto &[key, value] : vars) {
        contents << key << " = " << value << '\n';
      }
      if (file_handler::write_file(config::sunshine.config_file.c_str(), contents.str()) != 0) {
        response->write(SimpleWeb::StatusCode::server_error_internal_server_error);
        return;
      }
      send_response(response, {{"status", true}, {"restart_required", true}});
    } catch (const std::exception &e) {
      bad_request(response, request, e.what());
    }
  }

  nlohmann::json internetRouter(const upnp::status_t &value) {
    nlohmann::json ports = nlohmann::json::array();
    for (const auto &port : value.ports)
      ports.push_back({{"protocol", port.protocol}, {"port", port.port}, {"mapped", port.mapped}});
    return {{"phase", value.phase}, {"local_address", value.local_address},
      {"external_address", value.external_address}, {"address_type", beam::internet::ipv4_scope(value.external_address)},
      {"ports", ports}};
  }

  /** @brief Internet settings and a passive snapshot of the original UPnP worker. */
  void getBeamInternet(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) return;
    const auto vars = config::parse_config(file_handler::read_file(config::sunshine.config_file.c_str()));
    const auto setting = [&](const char *key, const std::string &fallback) {
      const auto found = vars.find(key);
      return found == vars.end() || found->second.find_first_not_of(" \t\r\n") == std::string::npos ? fallback : found->second;
    };
    const auto upnp_value = setting("upnp", "disabled");
    const bool enabled = upnp_value == "enabled" || upnp_value == "true" || upnp_value == "1";
    const bool active = config::sunshine.flags[config::flag::UPNP];
    const auto family = setting("address_family", "ipv4");
    nlohmann::json ports = nlohmann::json::array();
    for (const auto &port : beam::internet::ports(config::sunshine.port))
      ports.push_back({{"protocol", port.protocol}, {"port", port.port}, {"purpose", port.purpose}});
    send_response(response, {{"status", true}, {"settings", {{"upnp", enabled}, {"address_family", family}}},
      {"running", {{"upnp", active}, {"address_family", config::sunshine.address_family},
        {"port", config::sunshine.port}, {"external_ip", config::nvhttp.external_ip}}},
      {"restart_required", enabled != active || family != config::sunshine.address_family},
      {"ports", ports}, {"router", internetRouter(upnp::status())}});
  }

  /** @brief Read router WAN/mapping information without changing the router. */
  void probeBeamInternet(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) return;
    send_response(response, {{"status", true}, {"router", internetRouter(upnp::probe())}});
  }

  /** @brief Persist Internet switches only; do not change the running session. */
  void saveBeamInternet(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) return;
    try {
      const auto input = nlohmann::json::parse(request->content.string());
      if (!input.is_object()) throw std::invalid_argument("Ожидались настройки подключения");
      for (const auto &[key, value] : input.items())
        if (key != "upnp" && key != "address_family") throw std::invalid_argument("Неизвестная настройка подключения");
      const bool enabled = input.at("upnp").get<bool>();
      const auto family = input.at("address_family").get<std::string>();
      if (family != "ipv4" && family != "both") throw std::invalid_argument("Некорректная настройка IPv6");
      auto vars = config::parse_config(file_handler::read_file(config::sunshine.config_file.c_str()));
      vars["upnp"] = enabled ? "enabled" : "disabled";
      vars["address_family"] = family;
      std::ostringstream contents;
      for (const auto &[key, value] : vars) contents << key << " = " << value << '\n';
      if (file_handler::write_file(config::sunshine.config_file.c_str(), contents.str()) != 0) {
        response->write(SimpleWeb::StatusCode::server_error_internal_server_error);
        return;
      }
      send_response(response, {{"status", true}, {"restart_required", enabled != bool(config::sunshine.flags[config::flag::UPNP]) || family != config::sunshine.address_family}});
    } catch (const std::exception &e) {
      bad_request(response, request, e.what());
    }
  }

  void getBeamEasyTier(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) return;
    std::lock_guard lock(beam::easytier::control_mutex);
    try { send_response(response, {{"status", true}, {"easytier", beam::easytier::snapshot()}}); }
    catch (...) { bad_request(response, request, "Не удалось прочитать настройки EasyTier"); }
  }
  void controlBeamEasyTier(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) return;
    std::lock_guard lock(beam::easytier::control_mutex);
    try {
      auto input = nlohmann::json::parse(request->content.string());
      const auto operation = input.at("operation").get<std::string>();
      if (input.size() != (operation == "configure" || operation == "invite" || operation == "export" || operation == "nodes" ? 2 : 1)) throw std::invalid_argument("Некорректная операция EasyTier");
      if (beam::easytier::setup_progress.busy() && operation != "stop") throw std::invalid_argument("Дождитесь настройки сети или отключите её");
      if (operation == "configure") beam::easytier::configure(input.at("settings"));
      else if (operation == "setup") beam::easytier::automatic_setup();
      else if (operation == "start") beam::easytier::start();
      else if (operation == "stop") beam::easytier::disable();
      else if (operation == "id") beam::easytier::assign_id();
      else if (operation == "nodes") beam::easytier::check_public_nodes(input.at("peers").get<std::string>());
      else if (operation == "export") {
        auto response_data = nlohmann::json {{"status", true}, {"configuration", beam::easytier::external_configuration(input.at("peers").get<std::string>())},
          {"filename", "Beam-EasyTier-client.toml"}};
        SimpleWeb::CaseInsensitiveMultimap headers {{"Content-Type", "application/json"}, {"Cache-Control", "no-store"}};
        response->write(response_data.dump(), headers); return;
      }
      else if (operation == "invite") {
        auto response_data = nlohmann::json {{"status", true}, {"invitation", beam::easytier::invitation(input.at("peers").get<std::string>())}};
        SimpleWeb::CaseInsensitiveMultimap headers {{"Content-Type", "application/json"}, {"Cache-Control", "no-store"}};
        response->write(response_data.dump(), headers); return;
      } else throw std::invalid_argument("Неизвестная операция EasyTier");
      send_response(response, {{"status", true}, {"easytier", beam::easytier::snapshot()}});
    } catch (const std::exception &e) { bad_request(response, request, e.what()); }
  }

  /** @brief Read Moonlight compatibility and outstanding PIN requests. */
  void getBeamMoonlight(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }
    send_response(response, nvhttp::moonlight_status());
  }

  /** @brief Change only Moonlight access; Beam accounts remain usable. */
  void saveBeamMoonlight(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }
    try {
      const auto input = nlohmann::json::parse(request->content.string());
      const bool saved = nvhttp::moonlight_enable(input.at("enabled").get<bool>());
      send_response(response, {{"status", saved}, {"error", saved ? "" : "Не удалось сохранить настройку"}});
    } catch (const std::exception &e) {
      bad_request(response, request, "Некорректная настройка Moonlight");
    }
  }

  /** @brief Approve one PIN request with an explicitly selected Beam account. */
  void saveBeamMoonlightPin(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }
    try {
      const auto input = nlohmann::json::parse(request->content.string());
      const auto id = input.at("pairing_id").get<std::string>();
      const auto user = input.at("user").get<std::string>();
      const auto pin = input.at("pin").get<std::string>();
      const bool accepted = !id.empty() && !user.empty() && nvhttp::pin(pin, input.value("name", ""), id, user);
      send_response(response, {{"status", accepted}, {"error", accepted ? "" : "Запрос истёк или пользователь недоступен. Выберите сервер в Moonlight ещё раз."}});
    } catch (const std::exception &e) {
      bad_request(response, request, "Укажите запрос сопряжения, PIN и пользователя");
    }
  }

  /** @brief Reject one PIN request without affecting other devices. */
  void refuseBeamMoonlightPin(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }
    try {
      const auto input = nlohmann::json::parse(request->content.string());
      send_response(response, {{"status", nvhttp::moonlight_refuse(input.at("pairing_id").get<std::string>())}});
    } catch (const std::exception &e) {
      bad_request(response, request, "Укажите запрос сопряжения");
    }
  }

  /** @brief Apply an account's rights to an existing PIN-paired device. */
  void assignBeamMoonlightClient(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }
    try {
      const auto input = nlohmann::json::parse(request->content.string());
      const bool saved = nvhttp::moonlight_assign(input.at("uuid").get<std::string>(), input.at("user").get<std::string>(), input.value("name", ""));
      send_response(response, {{"status", saved}, {"error", saved ? "" : "Устройство или пользователь недоступны"}});
    } catch (const std::exception &e) {
      bad_request(response, request, "Укажите устройство и пользователя");
    }
  }

  /**
   * @brief Return the independent Beam and PIN connection notification settings.
   * @api_examples{/api/beam/notifications| GET| null}
   */
  void getBeamNotifications(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }
    const auto settings = beam::users::notifications();
    send_response(response, {{"status", true}, {"notifications", {{"beam", settings.beam}, {"moonlight", settings.moonlight}, {"connected", settings.connected}, {"disconnected", settings.disconnected}}}});
  }

  /**
   * @brief Persist notification settings without changing accounts or active sessions.
   * @api_examples{/api/beam/notifications| POST| {"beam":true,"moonlight":false}}
   */
  void saveBeamNotifications(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }
    try {
      const auto input = nlohmann::json::parse(request->content.string());
      auto settings = beam::users::notifications();
      settings.beam = input.at("beam").get<bool>();
      settings.moonlight = input.at("moonlight").get<bool>();
      settings.connected = input.value("connected", settings.connected);
      settings.disconnected = input.value("disconnected", settings.disconnected);
      beam::users::set_notifications(settings);
      send_response(response, {{"status", true}});
    } catch (const std::exception &e) {
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Serve the Beam screens page to an authenticated administrator.
   */
  void getScreensPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }
    response->write(file_handler::read_file(WEB_DIR "screens.html"), {
      {"Content-Type", "text/html; charset=utf-8"}, {"X-Frame-Options", "DENY"},
      {"Content-Security-Policy", "frame-ancestors 'none';"},
    });
  }

  /** @brief Direct Internet setup page. */
  void getInternetPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) return;
    response->write(file_handler::read_file(WEB_DIR "internet.html"), {
      {"Content-Type", "text/html; charset=utf-8"}, {"X-Frame-Options", "DENY"},
      {"Content-Security-Policy", "frame-ancestors 'none';"},
    });
  }

  /**
   * @brief Beam: the users page.
   */
  void getUsersPage(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request, true)) {
      return;
    }

    print_req(request);

    std::string content = file_handler::read_file(WEB_DIR "users.html");
    SimpleWeb::CaseInsensitiveMultimap headers;
    headers.emplace("Content-Type", "text/html; charset=utf-8");
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    response->write(content, headers);
  }

  /**
   * @brief Beam: users, the host's screens (for the allowed screens) and how many devices
   *        each user is logged in on.
   *
   * @api_examples{/api/beam/users| GET| null}
   */
  void getBeamUsers(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::map<std::string, int> devices;
    for (const auto &client : nvhttp::get_all_clients()) {
      const auto user = client.value("beam_user", ""s);
      if (!user.empty()) {
        devices[user]++;
      }
    }

    nlohmann::json output_tree;
    output_tree["users"] = nlohmann::json::array();
    for (const auto &user : beam::users::list()) {
      output_tree["users"].push_back({
        {"name", user.name},
        {"control", user.control},
        {"gamepad", user.gamepad},
        {"drawing", user.drawing},
        {"displays", user.displays},
        {"enabled", user.enabled},
        {"silent", user.silent},
        {"devices", devices[user.name]},
      });
    }
    output_tree["displays"] = nlohmann::json::array();
    for (const auto &display : beam::displays::list()) {
      output_tree["displays"].push_back({
        {"id", display.id},
        {"name", display.name},
        {"number", display.number},
        {"width", display.width},
        {"height", display.height},
        {"primary", display.primary},
      });
    }
    output_tree["status"] = true;
    send_response(response, output_tree);
  }

  /**
   * @brief Beam: create or change a user.
   * @details `old_name` is empty for a new user. An empty `password` keeps the current one;
   *          a new password, or a disabled user, logs the user's devices out.
   *
   * @api_examples{/api/beam/users| POST| {"name":"ivan","password":"secret","control":true,"displays":[],"enabled":true}}
   */
  void saveBeamUser(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      const nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      beam::users::user_t user;
      user.name = input_tree.value("name", "");
      user.control = input_tree.value("control", true);
      user.displays = input_tree.value("displays", std::vector<std::string> {});
      user.enabled = input_tree.value("enabled", true);
      user.silent = input_tree.value("silent", false);
      const std::string old_name = input_tree.value("old_name", "");
      const auto previous = old_name.empty() ? std::nullopt : beam::users::find(old_name);
      user.gamepad = input_tree.value("gamepad", previous ? previous->gamepad : user.control);
      user.drawing = input_tree.value("drawing", previous ? previous->drawing : user.name == "admin");
      std::string password = input_tree.value("password", "");

      nlohmann::json output_tree;
      if (!old_name.empty() && old_name != user.name) {
        output_tree["status"] = false;
        output_tree["error"] = "Переименование не поддерживается: создайте нового пользователя";
        send_response(response, output_tree);
        return;
      }

      const auto error = nvhttp::beam_save_user(user, old_name, password);
      std::fill(password.begin(), password.end(), '\0');
      if (!error.empty()) {
        output_tree["status"] = false;
        output_tree["error"] = error;
        send_response(response, output_tree);
        return;
      }

      BOOST_LOG(info) << "Beam: user ["sv << user.name << "] saved"sv;
      output_tree["status"] = true;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SaveBeamUser: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Beam: delete a user; the user's devices are logged out.
   *
   * @api_examples{/api/beam/users/delete| POST| {"name":"ivan"}}
   */
  void deleteBeamUser(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      const nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      const std::string name = input_tree.value("name", "");

      nlohmann::json output_tree;
      const bool removed = nvhttp::beam_remove_user(name);
      output_tree["status"] = removed;
      if (removed) BOOST_LOG(info) << "Beam: user ["sv << name << "] deleted"sv;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "DeleteBeamUser: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  void updateClient(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      nlohmann::json output_tree;
      std::string uuid = input_tree.value("uuid", "");
      std::string name = input_tree.value("name", "");
      std::string display_mode = input_tree.value("display_mode", "");
      bool enable_legacy_ordering = input_tree.value("enable_legacy_ordering", true);
      bool allow_client_commands = input_tree.value("allow_client_commands", true);
      bool always_use_virtual_display = input_tree.value("always_use_virtual_display", false);
      auto do_cmds = nvhttp::extract_command_entries(input_tree, "do");
      auto undo_cmds = nvhttp::extract_command_entries(input_tree, "undo");
      auto perm = static_cast<crypto::PERM>(input_tree.value("perm", static_cast<uint32_t>(crypto::PERM::_no)) & static_cast<uint32_t>(crypto::PERM::_all));
      output_tree["status"] = nvhttp::update_device_info(
        uuid,
        name,
        display_mode,
        do_cmds,
        undo_cmds,
        perm,
        enable_legacy_ordering,
        allow_client_commands,
        always_use_virtual_display
      );
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "Update Client: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Unpair a client.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The body for the POST request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *  "uuid": "<uuid>"
   * }
   * @endcode
   *
   * @api_examples{/api/clients/unpair| POST| {"uuid":"1234"}}
   */
  void unpair(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      nlohmann::json output_tree;
      std::string uuid = input_tree.value("uuid", "");
      output_tree["status"] = nvhttp::unpair_client(uuid);
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "Unpair: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Unpair all clients.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/clients/unpair-all| POST| null}
   */
  void unpairAll(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    const bool saved = nvhttp::erase_all_clients();
    if (saved) proc::proc.terminate();
    nlohmann::json output_tree;
    output_tree["status"] = saved;
    send_response(response, output_tree);
  }

  /**
   * @brief Get the configuration settings.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void getConfig(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["platform"] = SUNSHINE_PLATFORM;
    output_tree["version"] = beam::product_version();
    output_tree["locale"] = config::sunshine.locale;
    output_tree["origin_web_ui_allowed"] = config::nvhttp.origin_web_ui_allowed;
    output_tree["port"] = config::sunshine.port;
#ifdef _WIN32
    output_tree["vdisplayStatus"] = (int)VDISPLAY::driverStatus();
#endif
    auto vars = config::parse_config(file_handler::read_file(config::sunshine.config_file.c_str()));
    for (auto &[name, value] : vars) {
      output_tree[name] = value;
    }
    send_response(response, output_tree);
  }

  /**
   * @brief Get the locale setting.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/configLocale| GET| null}
   */
  void getLocale(resp_https_t response, req_https_t request) {
    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = true;
    output_tree["locale"] = config::sunshine.locale;
    send_response(response, output_tree);
  }

  /**
   * @brief Save the configuration settings.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   * The body for the post request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "key": "value"
   * }
   * @endcode
   *
   * @attention{It is recommended to ONLY save the config settings that differ from the default behavior.}
   *
   * @api_examples{/api/config| POST| {"key":"value"}}
   */
  void saveConfig(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      // TODO: Input Validation
      std::stringstream config_stream;
      nlohmann::json output_tree;
      nlohmann::json input_tree = nlohmann::json::parse(ss);
      const auto exclusion_mode = input_tree.value("beam_audio_exclude_mode", std::string("native"));
      if (exclusion_mode != "native" && exclusion_mode != "devices")
        throw std::invalid_argument("Неизвестный режим исключения звука");
      if (input_tree.contains("beam_audio_exclude_app")) {
        const auto &value = input_tree.at("beam_audio_exclude_app");
        if (!value.is_string() || !beam::audio_exclusion::valid(value.get<std::string>()))
          throw std::invalid_argument("Укажите только имя файла программы, например Discord.exe");
        if (!value.get<std::string>().empty()) {
#ifdef _WIN32
          if (exclusion_mode == "devices") {
            const auto device = input_tree.value("beam_audio_capture_device", std::string());
            if (!beam::audio_route::valid_device(device) || input_tree.value("audio_sink", std::string()) != device ||
                input_tree.value("virtual_sink", std::string()) != device)
              throw std::invalid_argument("Выберите отдельное устройство трансляции и нажмите «Использовать устройство»");
            const auto devices = beam::routed_audio::devices();
            if (std::none_of(devices.begin(), devices.end(), [&](const auto &d) { return d.id == device; }))
              throw std::invalid_argument("Устройство трансляции недоступно. Проверьте аудиодрайвер и обновите список");
          } else if (!platf::process_audio::supported())
            throw std::invalid_argument("Исключение без драйвера требует обновлённой Windows 10 2004 или Windows 11. Для более старой Windows 10 выберите раздельные аудиоустройства");
#else
          throw std::invalid_argument("Исключение звука приложения доступно только в Windows");
#endif
        }
      }
      for (const auto &[k, v] : input_tree.items()) {
        if (v.is_null() || (v.is_string() && v.get<std::string>().empty())) {
          continue;
        }

        // v.dump() will dump valid json, which we do not want for strings in the config right now
        // we should migrate the config file to straight json and get rid of all this nonsense
        config_stream << k << " = " << (v.is_string() ? v.get<std::string>() : v.dump()) << std::endl;
      }
#ifdef BEAM_RUST_HOST
      std::lock_guard lock(beam::auto_config::config_mutex());
#endif
      if (file_handler::write_file(config::sunshine.config_file.c_str(), config_stream.str()) != 0) {
        throw std::runtime_error("Не удалось сохранить конфигурацию");
      }
      output_tree["status"] = true;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SaveConfig: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Upload a cover image.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/covers/upload| POST| {"key":"igdb_1234","url":"https://images.igdb.com/igdb/image/upload/t_cover_big_2x/abc123.png"}}
   */
  void uploadCover(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    std::stringstream ss;

    ss << request->content.rdbuf();
    try {
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      nlohmann::json output_tree;
      std::string key = input_tree.value("key", "");
      if (key.empty()) {
        bad_request(response, request, "Cover key is required");
        return;
      }
      std::string url = input_tree.value("url", "");
      const std::string coverdir = platf::appdata().string() + "/covers/";
      file_handler::make_directory(coverdir);
      std::string path = coverdir + http::url_escape(key) + ".png";
      if (!url.empty()) {
        if (http::url_get_host(url) != "images.igdb.com") {
          bad_request(response, request, "Only images.igdb.com is allowed");
          return;
        }
        if (!http::download_file(url, path)) {
          bad_request(response, request, "Failed to download cover");
          return;
        }
      } else {
        auto data = SimpleWeb::Crypto::Base64::decode(input_tree.value("data", ""));
        std::ofstream imgfile(path);
        imgfile.write(data.data(), static_cast<int>(data.size()));
      }
      output_tree["status"] = true;
      output_tree["path"] = path;
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "UploadCover: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Get the logs from the log file.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/logs| GET| null}
   */
  void getLogs(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);
    SimpleWeb::CaseInsensitiveMultimap headers;
    std::string contentType = "text/plain";
  #ifdef _WIN32
    contentType += "; charset=";
    contentType += currentCodePageToCharset();
  #endif
    headers.emplace("Content-Type", contentType);
    headers.emplace("X-Frame-Options", "DENY");
    headers.emplace("Content-Security-Policy", "frame-ancestors 'none';");
    headers.emplace("Cache-Control", "no-store");
    const auto args = request->parse_query_string();
    const auto tail_arg = args.find("tail");
    const bool tail = tail_arg != args.end() && tail_arg->second == "1";
    const std::filesystem::path path(config::sunshine.log_file);
    const auto before = beam::logs::etag(path, tail);
    const auto validator = request->header.find("If-None-Match");
    if (before && validator != request->header.end() && validator->second == *before) {
      headers.emplace("ETag", *before);
      response->write(SimpleWeb::StatusCode::redirection_not_modified, "", headers);
      return;
    }
    std::string content;
    if (tail) {
      auto result = beam::logs::read_tail(path);
      content = std::move(result.text);
      headers.emplace("X-Beam-Log-Truncated", result.truncated ? "1" : "0");
    } else {
      // Existing API consumers and the explicit full-log view keep the complete file.
      content = file_handler::read_file(config::sunshine.log_file.c_str());
    }
    const auto after = beam::logs::etag(path, tail);
    if (before && before == after) headers.emplace("ETag", *before);
    response->write(SimpleWeb::StatusCode::success_ok, content, headers);
  }

  /**
   * @brief Update existing credentials.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The body for the POST request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "currentUsername": "Current Username",
   *   "currentPassword": "Current Password",
   *   "newUsername": "New Username",
   *   "newPassword": "New Password",
   *   "confirmNewPassword": "Confirm New Password"
   * }
   * @endcode
   *
   * @api_examples{/api/password| POST| {"currentUsername":"admin","currentPassword":"admin","newUsername":"admin","newPassword":"admin","confirmNewPassword":"admin"}}
   */
  void savePassword(resp_https_t response, req_https_t request) {
    if ((!config::sunshine.username.empty() && !authenticate(response, request)) || !validateContentType(response, request, "application/json"))
      return;
    print_req(request);
    std::vector<std::string> errors;
    std::stringstream ss;
    ss << request->content.rdbuf();
    try {
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      nlohmann::json output_tree;
      std::string username = input_tree.value("currentUsername", "");
      std::string newUsername = input_tree.value("newUsername", "");
      std::string password = input_tree.value("currentPassword", "");
      std::string newPassword = input_tree.value("newPassword", "");
      std::string confirmPassword = input_tree.value("confirmNewPassword", "");
      if (newUsername.empty())
        newUsername = username;
      if (newUsername.empty()) {
        errors.push_back("Invalid Username");
      } else {
        if (config::sunshine.username.empty() ||
            (boost::iequals(username, config::sunshine.username) && password_matches(password))) {
          if (newPassword.empty() || newPassword != confirmPassword)
            errors.push_back("Password Mismatch");
          else {
            if (http::save_user_creds(config::sunshine.credentials_file, newUsername, newPassword) == 0 &&
                http::reload_user_creds(config::sunshine.credentials_file) == 0) {
#ifdef BEAM_RUST_HOST
              beam_web_session_clear();
#else
              sessionCookie.clear();
#endif
              output_tree["status"] = true;
            } else {
              errors.push_back("Could not save web credentials");
            }
          }
        } else {
          errors.push_back("Invalid Current Credentials");
        }
      }
      if (!errors.empty()) {
        std::string error = std::accumulate(errors.begin(), errors.end(), std::string(),
                                              [](const std::string &a, const std::string &b) {
                                                return a.empty() ? b : a + ", " + b;
                                              });
        bad_request(response, request, error);
        return;
      }
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SavePassword: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Send a PIN code to the host.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The body for the POST request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "pin": "<pin>",
   *   "name": "Friendly Client Name"
   * }
   * @endcode
   *
   * @api_examples{/api/pin| POST| {"pin":"1234","name":"My PC"}}
   */
  void savePin(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      std::stringstream ss;
      ss << request->content.rdbuf();
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      nlohmann::json output_tree;
      std::string pin = input_tree.value("pin", "");
      std::string name = input_tree.value("name", "");
      output_tree["status"] = nvhttp::pin(pin, name);
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "SavePin: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Reset the display device persistence.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/reset-display-device-persistence| POST| null}
   */
  void resetDisplayDevicePersistence(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    nlohmann::json output_tree;
    output_tree["status"] = display_device::reset_persistence();
    send_response(response, output_tree);
  }

  /**
   * @brief Restart Beam.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * @api_examples{/api/restart| POST| null}
   */
  void restart(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    proc::proc.terminate();

    // We may not return from this call
    platf::restart();
  }

  /**
   * @brief Quit Beam.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * On Windows, if running in a service, a special shutdown code is returned.
   */
  void quit(resp_https_t response, req_https_t request) {
    if (!authenticate(response, request)) {
      return;
    }

    print_req(request);

    BOOST_LOG(warning) << "Requested quit from config page!"sv;

    proc::proc.terminate();

#ifdef _WIN32
    if (GetConsoleWindow() == NULL) {
      lifetime::exit_sunshine(ERROR_SHUTDOWN_IN_PROGRESS, true);
    } else
#endif
    {
      lifetime::exit_sunshine(0, true);
    }
    // If exit fails, write a response after 5 seconds.
    std::thread write_resp([response]{
      std::this_thread::sleep_for(5s);
      response->write();
    });
    write_resp.detach();
  }

  /**
   * @brief Launch an application.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void launchApp(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      std::stringstream ss;
      ss << request->content.rdbuf();
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());

      // Check for required uuid field in body
      if (!input_tree.contains("uuid") || !input_tree["uuid"].is_string()) {
        bad_request(response, request, "Missing or invalid uuid in request body");
        return;
      }
      std::string uuid = input_tree["uuid"].get<std::string>();

      nlohmann::json output_tree;
      const auto &apps = proc::proc.get_apps();
      for (auto &app : apps) {
        if (app.uuid == uuid) {
          crypto::named_cert_t named_cert {
            .name = "",
            .uuid = http::unique_id,
            .perm = crypto::PERM::_all,
          };
          BOOST_LOG(info) << "Launching app ["sv << app.name << "] from web UI"sv;
          auto launch_session = nvhttp::make_launch_session(true, false, request->parse_query_string(), &named_cert);
          auto err = proc::proc.execute(app, launch_session);
          if (err) {
            bad_request(response, request, err == 503 ?
                        "Failed to initialize video capture/encoding. Is a display connected and turned on?" :
                        "Failed to start the specified application");
          } else {
            output_tree["status"] = true;
            send_response(response, output_tree);
          }
          return;
        }
      }
      BOOST_LOG(error) << "Couldn't find app with uuid ["sv << uuid << ']';
      bad_request(response, request, "Cannot find requested application");
    }
    catch (std::exception &e) {
      BOOST_LOG(warning) << "LaunchApp: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Disconnect a client.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   */
  void disconnect(resp_https_t response, req_https_t request) {
    if (!validateContentType(response, request, "application/json") || !authenticate(response, request)) {
      return;
    }

    print_req(request);

    try {
      std::stringstream ss;
      ss << request->content.rdbuf();
      nlohmann::json output_tree;
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      std::string uuid = input_tree.value("uuid", "");
      output_tree["status"] = nvhttp::find_and_stop_session(uuid, true);
      send_response(response, output_tree);
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "Disconnect: "sv << e.what();
      bad_request(response, request, e.what());
    }
  }

  /**
   * @brief Login the user.
   * @param response The HTTP response object.
   * @param request The HTTP request object.
   *
   * The body for the POST request should be JSON serialized in the following format:
   * @code{.json}
   * {
   *   "username": "<username>",
   *   "password": "<password>"
   * }
   * @endcode
   */
  void login(resp_https_t response, req_https_t request) {
    if (!checkIPOrigin(response, request) || !validateContentType(response, request, "application/json")) {
      return;
    }

    auto fg = util::fail_guard([&]{
      response->write(SimpleWeb::StatusCode::client_error_unauthorized);
    });

    try {
      std::stringstream ss;
      ss << request->content.rdbuf();
      nlohmann::json input_tree = nlohmann::json::parse(ss.str());
      std::string username = input_tree.value("username", "");
      std::string password = input_tree.value("password", "");
      if (!boost::iequals(username, config::sunshine.username) || !password_matches(password))
        return;
#ifdef BEAM_RUST_HOST
      std::string sessionCookieRaw(64, '\0');
      if (!beam_web_session_issue(config::sunshine.salt.data(), config::sunshine.salt.size(), sessionCookieRaw.data())) {
        throw std::runtime_error("Could not create an administrator session");
      }
#else
      std::string sessionCookieRaw = crypto::rand_alphabet(64);
      sessionCookie = util::hex(crypto::hash(sessionCookieRaw + config::sunshine.salt)).to_string();
      cookie_creation_time = std::chrono::steady_clock::now();
#endif
      const SimpleWeb::CaseInsensitiveMultimap headers {
        { "Set-Cookie", "auth=" + sessionCookieRaw + "; Secure; HttpOnly; SameSite=Strict; Max-Age=2592000; Path=/" }
      };
      response->write(headers);
      fg.disable();
    } catch (std::exception &e) {
      BOOST_LOG(warning) << "Web UI Login failed: ["sv << net::addr_to_normalized_string(request->remote_endpoint().address())
                               << "]: "sv << e.what();
      response->write(SimpleWeb::StatusCode::server_error_internal_server_error);
      fg.disable();
      return;
    }
  }

  /**
   * @brief Start the HTTPS server.
   */
  bool start() {
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);
    auto port_https = net::map_port(PORT_HTTPS);
    auto address_family = net::af_from_enum_string(config::sunshine.address_family);
    https_server_t server { config::nvhttp.cert, config::nvhttp.pkey };
    beam::http::fallback(server, "DELETE", [](resp_https_t response, req_https_t request) {
      bad_request(response, request);
    });
    beam::http::fallback(server, "PATCH", [](resp_https_t response, req_https_t request) {
      bad_request(response, request);
    });
    beam::http::fallback(server, "POST", [](resp_https_t response, req_https_t request) {
      bad_request(response, request);
    });
    beam::http::fallback(server, "PUT", [](resp_https_t response, req_https_t request) {
      bad_request(response, request);
    });
    beam::http::fallback(server, "GET", not_found);
    beam::http::route(server, "GET", "/", getIndexPage);
    beam::http::route(server, "GET", "/pin", getPinPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/apps", getAppsPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/config", getConfigPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/password", getPasswordPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/users", getUsersPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/screens", getScreensPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/internet", getInternetPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/api/beam/internet", getBeamInternet);
    beam::http::route(server, "POST", "/api/beam/internet", saveBeamInternet);
    beam::http::route(server, "POST", "/api/beam/internet/router", probeBeamInternet);
    beam::http::route(server, "GET", "/api/beam/easytier", getBeamEasyTier);
    beam::http::route(server, "POST", "/api/beam/easytier", controlBeamEasyTier);
#ifdef BEAM_RUST_HOST
    beam::http::route(server, "GET", "/api/beam/auto-tune", getBeamAutoTune);
    beam::http::route(server, "POST", "/api/beam/auto-tune", runBeamAutoTune);
    beam::http::route(server, "POST", "/api/beam/auto-tune/restart", restartBeamAutoTune);
#endif
    beam::http::route(server, "GET", "/api/beam/screens", getBeamScreens);
    beam::http::route(server, "POST", "/api/beam/screens", saveBeamScreens);
    beam::http::route(server, "GET", "/api/beam/moonlight", getBeamMoonlight);
    beam::http::route(server, "POST", "/api/beam/moonlight", saveBeamMoonlight);
    beam::http::route(server, "POST", "/api/beam/moonlight/pin", saveBeamMoonlightPin);
    beam::http::route(server, "DELETE", "/api/beam/moonlight/pin", refuseBeamMoonlightPin);
    beam::http::route(server, "POST", "/api/beam/moonlight/client", assignBeamMoonlightClient);
    beam::http::route(server, "GET", "/api/beam/notifications", getBeamNotifications);
    beam::http::route(server, "POST", "/api/beam/notifications", saveBeamNotifications);
    beam::http::route(server, "GET", "/api/beam/users", getBeamUsers);
    beam::http::route(server, "POST", "/api/beam/users", saveBeamUser);
    beam::http::route(server, "POST", "/api/beam/users/delete", deleteBeamUser);
    beam::http::route(server, "GET", "/welcome", getWelcomePage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/login", getLoginPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "GET", "/troubleshooting", getTroubleshootingPage, beam::http::RouteKind::optional_slash);
    beam::http::route(server, "POST", "/api/login", login);
    beam::http::route(server, "POST", "/api/pin", savePin);
    beam::http::route(server, "GET", "/api/apps", getApps);
    beam::http::route(server, "POST", "/api/apps", saveApp);
    beam::http::route(server, "POST", "/api/apps/reorder", reorderApps);
    beam::http::route(server, "POST", "/api/apps/delete", deleteApp);
    beam::http::route(server, "POST", "/api/apps/launch", launchApp);
    beam::http::route(server, "POST", "/api/apps/close", closeApp);
    beam::http::route(server, "GET", "/api/logs", getLogs);
    beam::http::route(server, "GET", "/api/config", getConfig);
    // Beam: executable names for the audio exclusion picker; "audio" lists those playing sound now.
    beam::http::route(server, "GET", "/api/audio-applications", [](resp_https_t response, req_https_t request) {
      if (!authenticate(response, request)) return;
#ifdef _WIN32
      const bool supported = platf::process_audio::supported();
      nlohmann::json devices = nlohmann::json::array();
      for (const auto &d : beam::routed_audio::devices())
        devices.push_back({{"id", d.id}, {"name", d.name}, {"default", d.is_default}});
      const auto query = request->parse_query_string();
      const auto app = query.find("app"), device = query.find("device");
      int route_status = static_cast<int>(beam::audio_route::status::unavailable);
      if (app != query.end() && device != query.end())
        route_status = static_cast<int>(beam::routed_audio::inspect(app->second, device->second));
      const auto applications = platf::process_audio::applications();
      send_response(response, {{"status", true}, {"supported", supported},
        {"routing_supported", true}, {"devices", devices}, {"route_status", route_status},
        {"applications", applications.running},
        {"audio", applications.audible}});
#else
      send_response(response, {{"status", true}, {"supported", false}, {"applications", nlohmann::json::array()},
        {"audio", nlohmann::json::array()}});
#endif
    });
    beam::http::route(server, "POST", "/api/config", saveConfig);
    beam::http::route(server, "GET", "/api/configLocale", getLocale);
    beam::http::route(server, "POST", "/api/restart", restart);
    beam::http::route(server, "POST", "/api/quit", quit);
    beam::http::route(server, "POST", "/api/reset-display-device-persistence", resetDisplayDevicePersistence);
    beam::http::route(server, "POST", "/api/password", savePassword);
    beam::http::route(server, "POST", "/api/clients/unpair-all", unpairAll);
    beam::http::route(server, "GET", "/api/clients/list", getClients);
    beam::http::route(server, "POST", "/api/clients/update", updateClient);
    beam::http::route(server, "POST", "/api/clients/unpair", unpair);
    beam::http::route(server, "POST", "/api/clients/disconnect", disconnect);
    beam::http::route(server, "POST", "/api/covers/upload", uploadCover);
    beam::http::route(server, "GET", "/images/beam.ico", getFaviconImage);
    beam::http::route(server, "GET", "/images/logo-beam-45.png", getBeamLogoImage);
    beam::http::route(server, "GET", "/assets/", getNodeModules, beam::http::RouteKind::directory);
    server.config.reuse_address = true;
    server.config.address = net::af_to_any_address_string(address_family);
    server.config.port = port_https;

    bool listener_failed = false;
    auto accept_and_run = [&](auto *server) {
      try {
        server->start([port_https](unsigned short port) {
          BOOST_LOG(info) << "Configuration UI available at [https://localhost:"sv << port << "]";
        });
      } catch (boost::system::system_error &err) {
        // It's possible the exception gets thrown after calling server->stop() from a different thread
        if (shutdown_event->peek())
          return;
        BOOST_LOG(fatal) << "Couldn't start Configuration HTTPS server on port ["sv << port_https << "]: "sv << err.what();
        listener_failed = true;
        shutdown_event->raise(true);
        return;
      }
    };
    std::thread tcp { accept_and_run, &server };

    // Wait for any event
    shutdown_event->view();

    server.stop();

    tcp.join();
    return !listener_failed;
  }
}  // namespace confighttp
