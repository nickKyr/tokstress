#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <asio.hpp>
#include <asio/ssl.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "tokstress/net/stream.hpp"

// TLS server verification by TlsStream, against a TLS server in this process whose certificate is
// generated here: the chain must be trusted and the certificate must be for the host connected to.

namespace {

/// A self-signed certificate for `localhost` and 127.0.0.1, and its key, as PEM.
struct TestCertificate {
    std::string cert_pem;
    std::string key_pem;
};

std::string to_pem(const std::function<int(BIO*)>& write) {
    const std::unique_ptr<BIO, decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()), BIO_free);
    if (write(bio.get()) != 1) {
        return {};
    }
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio.get(), &data);
    return {data, static_cast<std::size_t>(size)};
}

TestCertificate make_certificate() {
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"), EVP_PKEY_free);
    const std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
    X509_set_version(cert.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert.get()), -60);
    X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600);
    X509_set_pubkey(cert.get(), key.get());
    X509_NAME* name = X509_get_subject_name(cert.get());
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                               reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0);
    X509_set_issuer_name(cert.get(), name);
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, cert.get(), cert.get(), nullptr, nullptr, 0);
    for (const auto& [nid, value] :
         {std::pair{NID_basic_constraints, "critical,CA:TRUE"},
          std::pair{NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1"}}) {
        X509_EXTENSION* extension = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
        X509_add_ext(cert.get(), extension, -1);
        X509_EXTENSION_free(extension);
    }
    X509_sign(cert.get(), key.get(), EVP_sha256());
    return {to_pem([&](BIO* bio) { return PEM_write_bio_X509(bio, cert.get()); }),
            to_pem([&](BIO* bio) {
                return PEM_write_bio_PrivateKey(bio, key.get(), nullptr, nullptr, 0, nullptr,
                                                nullptr);
            })};
}

const TestCertificate& certificate() {
    static const TestCertificate cert = make_certificate();
    return cert;
}

/// Connects to a one-shot TLS server presenting `certificate()` and returns the client's handshake
/// result, as `Http1Client` would see it, for server name `host`. `trust` adds the certificate to
/// the client's trusted CAs. `sni`, if given, receives the server name the server was sent
/// (nullopt: none).
asio::error_code handshake(const std::string& host, bool trust = true,
                           std::optional<std::string>* sni = nullptr) {
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io, {asio::ip::make_address("127.0.0.1"), 0});
    const auto port = acceptor.local_endpoint().port();

    std::optional<std::string> seen_sni;
    std::thread server([&acceptor, &seen_sni, &cert = certificate()] {
        asio::ssl::context ctx(asio::ssl::context::tls_server);
        ctx.use_certificate(asio::buffer(cert.cert_pem), asio::ssl::context::pem);
        ctx.use_private_key(asio::buffer(cert.key_pem), asio::ssl::context::pem);
        asio::error_code ec;
        asio::ip::tcp::socket socket = acceptor.accept(ec);
        if (ec) {
            return;
        }
        asio::ssl::stream<asio::ip::tcp::socket> stream(std::move(socket), ctx);
        stream.handshake(asio::ssl::stream_base::server, ec);  // fails if the client rejects us
        if (const char* name =
                SSL_get_servername(stream.native_handle(), TLSEXT_NAMETYPE_host_name)) {
            seen_sni = name;
        }
    });

    asio::ssl::context client_ctx(asio::ssl::context::tls_client);
    client_ctx.set_verify_mode(asio::ssl::verify_peer);  // as Worker sets it
    if (trust) {
        client_ctx.add_certificate_authority(asio::buffer(certificate().cert_pem));
    }
    asio::ip::tcp::socket socket(io);
    socket.connect({asio::ip::make_address("127.0.0.1"), port});
    tokstress::net::TlsStream tls(std::move(socket), client_ctx);
    std::optional<asio::error_code> result;
    asio::co_spawn(io, tls.async_handshake(host),
                   [&result](const std::exception_ptr&, asio::error_code ec) { result = ec; });
    io.run();
    tls.close();
    server.join();
    if (sni != nullptr) {
        *sni = seen_sni;
    }
    EXPECT_TRUE(result.has_value());
    return result.value_or(asio::error::operation_aborted);
}

}  // namespace

TEST(TlsVerification, AcceptsATrustedCertificateForTheHost) {
    EXPECT_FALSE(handshake("localhost")) << "DNS name in the certificate";
    EXPECT_FALSE(handshake("127.0.0.1")) << "IP address in the certificate";
}

TEST(TlsVerification, RejectsATrustedCertificateForAnotherHost) {
    // The chain is valid; only the name is wrong. Without the host name check this connects.
    const auto ec = handshake("api.example.com");
    ASSERT_TRUE(ec);
    EXPECT_EQ(ec.category(), asio::error::get_ssl_category()) << ec.message();
    EXPECT_TRUE(handshake("127.0.0.2")) << "another IP address";
}

TEST(TlsVerification, SendsTheHostNameButNoIpAddressAsSni) {
    std::optional<std::string> sni;
    EXPECT_FALSE(handshake("localhost", true, &sni));
    EXPECT_EQ(sni, "localhost");
    EXPECT_FALSE(handshake("127.0.0.1", true, &sni));
    EXPECT_EQ(sni, std::nullopt) << "RFC 6066 does not allow an IP address in SNI";
}

TEST(TlsVerification, RejectsAnUntrustedCertificate) {
    EXPECT_TRUE(handshake("localhost", /*trust=*/false));
}
