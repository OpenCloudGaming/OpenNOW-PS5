/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host-test mbedtls adjustments (MBEDTLS_USER_CONFIG_FILE) for tools/test-classic-media.sh:
   PSA's generated driver wrappers need jsonschema/jinja2, which the test image lacks, so the
   host build drops PSA and TLS 1.3 (the classic code only uses DTLS 1.2) and turns on the
   DTLS-SRTP extension the PS5 build enables for libpeer. */
#undef MBEDTLS_USE_PSA_CRYPTO
#undef MBEDTLS_SSL_PROTO_TLS1_3
#undef MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#undef MBEDTLS_SSL_EARLY_DATA
#undef MBEDTLS_LMS_C
#undef MBEDTLS_PSA_CRYPTO_STORAGE_C
#undef MBEDTLS_PSA_ITS_FILE_C
#undef MBEDTLS_PSA_CRYPTO_SE_C
#undef MBEDTLS_PSA_CRYPTO_C
#ifndef MBEDTLS_SSL_DTLS_SRTP
#define MBEDTLS_SSL_DTLS_SRTP
#endif
