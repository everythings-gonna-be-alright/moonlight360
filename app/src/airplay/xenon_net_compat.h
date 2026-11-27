/* What UxPlay's network code names that xsdk's BSD sockets lack, for the console build only (CMakeLists.txt includes
 * this ahead of every UxPlay file). XAM's sockets are Winsock's underneath, so the option numbers are Winsock 2's,
 * as moonlight-common-c's IP_TTL=4 is: XAM takes or refuses each at run time, and UxPlay logs a refusal and goes on.
 *
 * - IPv6: types and constants only. XAM has no IPv6, so socket(AF_INET6) fails and UxPlay carries on with IPv4
 *   (httpd.c and mdnsd.c both allow for that).
 * - Multicast (mDNS): IP_ADD_MEMBERSHIP and the rest. Whether XAM takes them is what the console log will say;
 *   mdnsd.c is patched to keep announcing if it doesn't (MDNSD_SEND_ONLY_FALLBACK).
 * - TCP keepalive's SOL_TCP level and interval and count: set, and refused or not; nothing depends on them. */
#pragma once

#include <netinet/in.h>
#include <stdint.h>
#include <sys/socket.h>

#ifndef AF_INET6
#define AF_INET6 23
#endif
#ifndef PF_INET6
#define PF_INET6 AF_INET6
#endif
#ifndef IPPROTO_IPV6
#define IPPROTO_IPV6 41
#endif

struct in6_addr {
    uint8_t s6_addr[16];
};

struct sockaddr_in6 {
    uint16_t sin6_family;
    uint16_t sin6_port;
    uint32_t sin6_flowinfo;
    struct in6_addr sin6_addr;
    uint32_t sin6_scope_id;
};

struct ipv6_mreq {
    struct in6_addr ipv6mr_multiaddr;
    unsigned int ipv6mr_interface;
};

static const struct in6_addr in6addr_any = { { 0 } };

#define IPV6_MULTICAST_IF 9
#define IPV6_MULTICAST_HOPS 10
#define IPV6_MULTICAST_LOOP 11
#define IPV6_JOIN_GROUP 12
#define IPV6_V6ONLY 27

#define IN6_IS_ADDR_UNSPECIFIED(a) 1
#define IN6_IS_ADDR_LOOPBACK(a) 0
#define IN6_IS_ADDR_LINKLOCAL(a) 0

static inline unsigned int if_nametoindex(const char *name)
{
    (void)name;
    return 0;
}

#ifndef IFF_MULTICAST
#define IFF_MULTICAST 0x1000
#endif

/* Multicast, Winsock 2's numbers (ws2ipdef.h). */
#ifndef IP_MULTICAST_IF
#define IP_MULTICAST_IF 9
#define IP_MULTICAST_TTL 10
#define IP_MULTICAST_LOOP 11
#define IP_ADD_MEMBERSHIP 12
#define IP_DROP_MEMBERSHIP 13
struct ip_mreq {
    struct in_addr imr_multiaddr;
    struct in_addr imr_interface;
};
#endif

#ifndef SOL_TCP
#define SOL_TCP IPPROTO_TCP
#endif
#ifndef TCP_KEEPCNT
#define TCP_KEEPCNT 16
#endif
#ifndef TCP_KEEPINTVL
#define TCP_KEEPINTVL 17
#endif

/* Named in raop_ntp.c's flush, which the patch skips here for a poll() loop. */
#ifndef FIONREAD
#define FIONREAD 0x4004667F
#endif
