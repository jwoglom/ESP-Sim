# The simulated Tandem pump. Portable C but for crypto_mbedtls.c, which takes
# HMAC and EC-JPAKE from mbed TLS (CONFIG_MBEDTLS_ECJPAKE_C).
idf_component_register(
    SRC_DIRS src
    INCLUDE_DIRS include
    PRIV_REQUIRES mbedtls
)
# What the pump reports of a dose is worked out in doubles, step for step as
# faketandem does: a fused multiply-add would round one of those steps apart.
target_compile_options(${COMPONENT_LIB} PRIVATE -ffp-contract=off)
