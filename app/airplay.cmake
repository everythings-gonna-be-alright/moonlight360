# The AirPlay receiver: UxPlay's protocol library (third_party/uxplay/lib) with libplist, on Mbed TLS and Monocypher
# instead of OpenSSL (src/airplay/crypto_mbedtls.c and the openssl/ shim). Included by CMakeLists.txt for the console
# and by dev/airplay_test for the desktop, which set TP (third_party) and AIRPLAY_SRC (app/src/airplay) first, and have
# the mbedcrypto target.

set(UX "${TP}/uxplay/lib")
set(PL "${TP}/libplist")
set(MC "${TP}/monocypher/src")

# --- libplist: binary and XML property lists (AirPlay's messages) -------------------------------------------------
add_library(airplay_plist STATIC
  ${PL}/src/plist.c ${PL}/src/bplist.c ${PL}/src/xplist.c ${PL}/src/base64.c ${PL}/src/bytearray.c
  ${PL}/src/common.c ${PL}/src/hashtable.c ${PL}/src/ptrarray.c ${PL}/src/time64.c ${PL}/src/jplist.c ${PL}/src/jsmn.c ${PL}/src/oplist.c
  ${PL}/src/out-default.c ${PL}/src/out-plutil.c ${PL}/src/out-limd.c
  ${PL}/libcnary/node.c ${PL}/libcnary/node_list.c)
target_include_directories(airplay_plist PUBLIC ${PL}/include PRIVATE ${PL}/src ${PL}/libcnary/include)
target_compile_definitions(airplay_plist PRIVATE PACKAGE_STRING="libplist" PACKAGE_VERSION="2.8.1" HAVE_STRNDUP HAVE_MEMMEM
  HAVE_GMTIME_R HAVE_LOCALTIME_R)
target_compile_options(airplay_plist PRIVATE -w)

# --- Monocypher: X25519 and Ed25519 -------------------------------------------------------------------------------
add_library(airplay_monocypher STATIC ${MC}/monocypher.c ${MC}/optional/monocypher-ed25519.c)
target_include_directories(airplay_monocypher PUBLIC ${MC} ${MC}/optional)

# --- UxPlay's library, less its OpenSSL crypto, SRP (PIN pairing) and Apple's dns_sd -------------------------------
add_library(airplay_uxplay STATIC
  ${UX}/byteutils.c ${UX}/compat.c ${UX}/dnssd.c ${UX}/fairplay_playfair.c ${UX}/http_request.c
  ${UX}/http_response.c ${UX}/httpd.c ${UX}/logger.c ${UX}/mirror_buffer.c ${UX}/netutils.c ${UX}/pairing.c
  ${UX}/raop.c ${UX}/raop_buffer.c ${UX}/raop_ntp.c ${UX}/raop_rtp.c ${UX}/raop_rtp_mirror.c ${UX}/utils.c
  ${UX}/airplay_video.c
  ${UX}/mdnsd/mdnsd.c ${UX}/mdnsd/dnssd_mdnsd.c
  ${UX}/llhttp/api.c ${UX}/llhttp/http.c ${UX}/llhttp/llhttp.c
  ${UX}/playfair/hand_garble.c ${UX}/playfair/modified_md5.c ${UX}/playfair/omg_hax.c ${UX}/playfair/playfair.c
  ${UX}/playfair/sap_hash.c
  ${UX}/fairplay_v2/fairplay_v2.c
  ${AIRPLAY_SRC}/crypto_mbedtls.c ${AIRPLAY_SRC}/srp_stub.c ${AIRPLAY_SRC}/airplay_server.c)
# The openssl/ shim comes before any real OpenSSL a desktop might have.
target_include_directories(airplay_uxplay BEFORE PUBLIC ${AIRPLAY_SRC} ${UX} ${UX}/mdnsd ${UX}/playfair
  ${UX}/fairplay_v2 ${UX}/llhttp)
target_compile_definitions(airplay_uxplay PRIVATE NOHOLD PLIST_210 PLIST_230)
target_compile_options(airplay_uxplay PRIVATE -w)
target_link_libraries(airplay_uxplay PUBLIC airplay_plist airplay_monocypher mbedcrypto m)
