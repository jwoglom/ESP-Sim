# The simulated Tandem pump. Portable C but for crypto_mbedtls.c, which takes
# HMAC and EC-JPAKE from mbed TLS (CONFIG_MBEDTLS_ECJPAKE_C).
idf_component_register(
    SRC_DIRS src
    INCLUDE_DIRS include
    PRIV_REQUIRES mbedtls
)
