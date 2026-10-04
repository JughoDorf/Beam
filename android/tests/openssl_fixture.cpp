// Test-only OpenSSL endpoint reproducing the released Beam 2.0.9 mTLS configuration.
// Never runs inside an APK. Only loopback connections and disposable certificates.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4) return 2;
    std::signal(SIGPIPE, SIG_IGN);
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx || SSL_CTX_use_certificate_file(ctx, argv[1], SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, argv[2], SSL_FILETYPE_PEM) != 1) return 3;
    // API 21 compatibility test uses TLS 1.2; the modern regression stays TLS 1.3 only.
    SSL_CTX_set_min_proto_version(ctx, argc == 4 && std::strcmp(argv[3], "legacy") == 0 ? TLS1_2_VERSION : TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
        [](int, X509_STORE_CTX *) { return 1; });
    // Deliberately leave session_id_context empty, as in released Beam 2.0.9.
    int listener = socket(AF_INET, SOCK_STREAM, 0), reuse = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(47400);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) || listen(listener, 16)) return 4;
    std::puts("READY: loopback OpenSSL mTLS fixture on 47400");
    std::fflush(stdout);
    for (;;) {
        int fd = accept(listener, nullptr, nullptr);
        if (fd < 0) continue;
        timeval timeout{8, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        SSL *tls = SSL_new(ctx);
        SSL_set_fd(tls, fd);
        if (SSL_accept(tls) == 1) {
            std::string request;
            char buffer[4096];
            while (request.size() < 16384 && request.find("\r\n\r\n") == std::string::npos) {
                int count = SSL_read(tls, buffer, sizeof(buffer));
                if (count <= 0) break;
                request.append(buffer, count);
            }
            const std::string body = "<root status_code=\"200\"><BeamServer>1</BeamServer><BeamUser>TLS regression</BeamUser></root>";
            const std::string response = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/xml\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            if (request.find("GET /serverinfo?") == 0) {
                SSL_write(tls, response.data(), response.size());
                std::puts("HTTP_OK");
            }
            SSL_shutdown(tls);
        } else {
            std::puts("HANDSHAKE_FAILED");
            ERR_print_errors_fp(stdout);
        }
        std::fflush(stdout);
        SSL_free(tls);
        close(fd);
    }
}
