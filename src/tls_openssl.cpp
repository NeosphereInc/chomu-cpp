// TLS from OpenSSL 3.5 or later, through ngtcp2's helper for it.
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <algorithm>

#include "platform.hpp"
#include "webtransport.hpp"

namespace chomu {
namespace {

/// Replaces OpenSSL's check of the certificate chain. OpenSSL itself still
/// checks that the server holds the certificate's key.
int check_certificate(X509_STORE_CTX* store, void* expected) {
  const Sha256& certificate = *static_cast<const Sha256*>(expected);
  X509* sent = X509_STORE_CTX_get0_cert(store);
  uint8_t digest[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  if (sent && X509_digest(sent, EVP_sha256(), digest, &size) &&
      std::equal(certificate.begin(), certificate.end(), digest, digest + size)) {
    return 1;
  }
  X509_STORE_CTX_set_error(store, X509_V_ERR_CERT_REJECTED);
  return 0;
}

}  // namespace

Tls::~Tls() {
  if (!context_) return;
  SSL* ssl = ngtcp2_crypto_ossl_ctx_get_ssl(context_);
  // The connection may be gone already.
  SSL_set_app_data(ssl, nullptr);
  SSL_free(ssl);
  ngtcp2_crypto_ossl_ctx_del(context_);
}

bool Tls::start(ngtcp2_crypto_conn_ref& connection, const std::string& host, const Sha256& certificate) {
  static const int initialized = ngtcp2_crypto_ossl_init();
  if (initialized != 0) return false;

  certificate_ = certificate;
  SSL_CTX* settings = SSL_CTX_new(TLS_client_method());
  if (!settings) return false;
  SSL_CTX_set_verify(settings, SSL_VERIFY_PEER, nullptr);
  SSL_CTX_set_cert_verify_callback(settings, check_certificate, &certificate_);
  SSL* ssl = SSL_new(settings);
  SSL_CTX_free(settings);  // `ssl` keeps its own hold on it.
  if (!ssl) return false;
  if (ngtcp2_crypto_ossl_ctx_new(&context_, ssl) != 0) {
    SSL_free(ssl);
    return false;
  }

  Bytes alpn = {static_cast<uint8_t>(kAlpn.size())};
  alpn.insert(alpn.end(), kAlpn.begin(), kAlpn.end());
  // TLS allows a server name, but not an address.
  ASN1_OCTET_STRING* address = a2i_IPADDRESS(host.c_str());
  bool named = address || SSL_set_tlsext_host_name(ssl, host.c_str()) == 1;
  ASN1_OCTET_STRING_free(address);
  SSL_set_app_data(ssl, &connection);
  SSL_set_connect_state(ssl);
  return named && SSL_set_alpn_protos(ssl, alpn.data(), static_cast<unsigned>(alpn.size())) == 0 &&
         ngtcp2_crypto_ossl_configure_client_session(ssl) == 0;
}

bool Tls::rejected_certificate() const {
  return SSL_get_verify_result(ngtcp2_crypto_ossl_ctx_get_ssl(context_)) != X509_V_OK;
}

}  // namespace chomu
