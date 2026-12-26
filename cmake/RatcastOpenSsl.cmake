# OpenSSL for Qt's network on Android, where nothing else gives Qt TLS (its
# plugin, qopensslbackend, is in the package, the libraries it loads are not):
# without them no https:// is fetched there. vcpkg's (Apache-2.0):
#
#   vcpkg install openssl --triplet arm64-android-release
#       --overlay-triplets=cmake/vcpkg-triplets
#
# Qt loads libssl_3.so and libcrypto_3.so — named so as Android's own
# libssl.so, BoringSSL, is another — and a library's name is written in it and
# in those that link it, so the port's static libraries are linked whole into
# two of these names here.
#
# RATCAST_WITH_OPENSSL: AUTO (use it if found), ON (require it), OFF (never).
# Sets RATCAST_OPENSSL_LIBS to the targets for the package to carry, none
# without it.

set(RATCAST_WITH_OPENSSL AUTO CACHE STRING
    "Carry OpenSSL in the Android package, for Qt's TLS: AUTO, ON or OFF")
set_property(CACHE RATCAST_WITH_OPENSSL PROPERTY STRINGS AUTO ON OFF)

set(RATCAST_OPENSSL_LIBS)
if(NOT RATCAST_WITH_OPENSSL STREQUAL "OFF")
    find_package(OpenSSL 3 QUIET)
    if(OPENSSL_FOUND)
        set(nothing "${CMAKE_CURRENT_BINARY_DIR}/openssl.c")
        file(CONFIGURE OUTPUT "${nothing}" CONTENT "typedef int ratcast_openssl;\n")
        foreach(name IN ITEMS crypto ssl)
            string(TOUPPER "OPENSSL_${name}_LIBRARY" archive)
            add_library(ratcast_openssl_${name} SHARED "${nothing}")
            # No moc's C++ in it, which the app's folder asks for: C alone.
            set_target_properties(ratcast_openssl_${name} PROPERTIES
                OUTPUT_NAME ${name}_3 AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
            # -Bsymbolic as OpenSSL's own shared build: its calls stay in it.
            target_link_libraries(ratcast_openssl_${name} PRIVATE
                "-Wl,-Bsymbolic" "-Wl,--whole-archive" "${${archive}}" "-Wl,--no-whole-archive")
            list(APPEND RATCAST_OPENSSL_LIBS ratcast_openssl_${name})
        endforeach()
        target_link_libraries(ratcast_openssl_ssl PRIVATE ratcast_openssl_crypto)
        message(STATUS "OpenSSL: ${OPENSSL_VERSION}")
    elseif(RATCAST_WITH_OPENSSL STREQUAL "ON")
        message(FATAL_ERROR "RATCAST_WITH_OPENSSL=ON but OpenSSL 3 was not found: vcpkg install "
                            "openssl --triplet arm64-android-release "
                            "--overlay-triplets=cmake/vcpkg-triplets")
    else()
        message(WARNING "OpenSSL 3 not found: the app fetches nothing over https on Android, "
                        "the releases' notes among it")
    endif()
endif()
