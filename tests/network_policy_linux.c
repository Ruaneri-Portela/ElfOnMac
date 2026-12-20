#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int parse_ipv4(const char *text, struct in_addr *address) {
  return text && inet_pton(AF_INET, text, address) == 1;
}

static int make_address(int family, const char *text, uint16_t port,
                        struct sockaddr_storage *storage, socklen_t *length) {
  memset(storage, 0, sizeof(*storage));
  if (family == AF_INET) {
    struct sockaddr_in *address = (struct sockaddr_in *)storage;
    address->sin_family = AF_INET;
    address->sin_port = htons(port);
    if (!text || inet_pton(AF_INET, text, &address->sin_addr) != 1)
      return -1;
    *length = sizeof(*address);
    return 0;
  }
  if (family == AF_INET6) {
    struct sockaddr_in6 *address = (struct sockaddr_in6 *)storage;
    address->sin6_family = AF_INET6;
    address->sin6_port = htons(port);
    if (!text || inet_pton(AF_INET6, text, &address->sin6_addr) != 1)
      return -1;
    *length = sizeof(*address);
    return 0;
  }
  return -1;
}

static uint16_t address_port(const struct sockaddr_storage *storage) {
  if (storage->ss_family == AF_INET)
    return ntohs(((const struct sockaddr_in *)storage)->sin_port);
  if (storage->ss_family == AF_INET6)
    return ntohs(((const struct sockaddr_in6 *)storage)->sin6_port);
  return 0;
}

static int expect_error(const char *label, int result, int expected_errno) {
  int saved = errno;
  if (result == -1 && saved == expected_errno)
    return 0;
  fprintf(stderr, "FAIL: %s returned %d errno=%d, expected -1/%d\n", label, result, saved,
          expected_errno);
  return -1;
}

static int check_socket_denied(int family, int type, const char *label) {
  errno = 0;
  int fd = socket(family, type, 0);
  if (fd >= 0) {
    close(fd);
    fprintf(stderr, "FAIL: socket succeeded with --net none (%s)\n", label);
    return -1;
  }
  if (errno != EACCES) {
    fprintf(stderr, "FAIL: --net none %s returned errno=%d, expected EACCES\n", label, errno);
    return -1;
  }
  return 0;
}

static int udp_loopback(int family, const char *address) {
  struct sockaddr_storage server_address, peer;
  socklen_t server_length, peer_length = sizeof(peer);
  if (make_address(family, address, 0, &server_address, &server_length))
    return -1;
  int server = socket(family, SOCK_DGRAM, 0);
  if (server < 0) {
    perror("udp loopback server socket");
    return -1;
  }
  if (bind(server, (struct sockaddr *)&server_address, server_length) != 0) {
    perror("udp loopback bind");
    close(server);
    return -1;
  }
  socklen_t got_length = sizeof(server_address);
  if (getsockname(server, (struct sockaddr *)&server_address, &got_length) != 0) {
    perror("udp loopback getsockname");
    close(server);
    return -1;
  }
  uint16_t port = address_port(&server_address);
  int client = socket(family, SOCK_DGRAM, 0);
  if (client < 0) {
    perror("udp loopback client socket");
    close(server);
    return -1;
  }
  if (connect(client, (struct sockaddr *)&server_address, server_length) != 0) {
    perror("udp loopback connect");
    close(client);
    close(server);
    return -1;
  }
  const char payload[] = "udp-loop";
  if (send(client, payload, sizeof(payload), 0) != (ssize_t)sizeof(payload)) {
    perror("udp loopback send");
    close(client);
    close(server);
    return -1;
  }
  char buffer[32] = {0};
  ssize_t received =
      recvfrom(server, buffer, sizeof(buffer), 0, (struct sockaddr *)&peer, &peer_length);
  int saved = errno;
  close(client);
  close(server);
  if (received != (ssize_t)sizeof(payload) || memcmp(buffer, payload, sizeof(payload)) != 0) {
    fprintf(stderr, "FAIL: udp loopback recv returned %zd errno=%d\n", received, saved);
    return -1;
  }
  if (peer.ss_family != family) {
    fprintf(stderr, "FAIL: udp loopback peer family=%d, expected %d\n", peer.ss_family, family);
    return -1;
  }
  return 0;
}

static int tcp_loopback(int family, const char *address) {
  struct sockaddr_storage listen_address;
  socklen_t listen_length;
  if (make_address(family, address, 0, &listen_address, &listen_length))
    return -1;
  int listener = socket(family, SOCK_STREAM, 0);
  if (listener < 0) {
    perror("tcp loopback socket");
    return -1;
  }
  if (bind(listener, (struct sockaddr *)&listen_address, listen_length) != 0) {
    perror("tcp loopback bind");
    close(listener);
    return -1;
  }
  if (listen(listener, 1) != 0) {
    perror("tcp loopback listen");
    close(listener);
    return -1;
  }
  if (getsockname(listener, (struct sockaddr *)&listen_address, &listen_length) != 0) {
    perror("tcp loopback getsockname");
    close(listener);
    return -1;
  }
  int client = socket(family, SOCK_STREAM, 0);
  if (client < 0) {
    perror("tcp loopback client socket");
    close(listener);
    return -1;
  }
  if (connect(client, (struct sockaddr *)&listen_address, listen_length) != 0) {
    perror("tcp loopback connect");
    close(client);
    close(listener);
    return -1;
  }
  int accepted = accept(listener, NULL, NULL);
  if (accepted < 0) {
    perror("tcp loopback accept");
    close(client);
    close(listener);
    return -1;
  }
  const char payload[] = "tcp-loop";
  char buffer[32] = {0};
  ssize_t received = -1;
  int saved = 0;
  if (send(client, payload, sizeof(payload), 0) == (ssize_t)sizeof(payload))
    received = recv(accepted, buffer, sizeof(buffer), 0);
  saved = errno;
  close(accepted);
  close(client);
  close(listener);
  if (received != (ssize_t)sizeof(payload) || memcmp(buffer, payload, sizeof(payload)) != 0) {
    fprintf(stderr, "FAIL: tcp loopback recv returned %zd errno=%d\n", received, saved);
    return -1;
  }
  return 0;
}

static int connect_denied(int family, int type, const char *address, uint16_t port,
                          const char *label) {
  struct sockaddr_storage target;
  socklen_t target_length;
  if (make_address(family, address, port, &target, &target_length))
    return -1;
  int fd = socket(family, type, 0);
  if (fd < 0) {
    perror("connect-denied socket");
    return -1;
  }
  errno = 0;
  int result = connect(fd, (struct sockaddr *)&target, target_length);
  int saved = errno;
  close(fd);
  return expect_error(label, result, ENETUNREACH);
}

static int sendto_denied(int family, const char *address, uint16_t port, const char *label) {
  struct sockaddr_storage target;
  socklen_t target_length;
  if (make_address(family, address, port, &target, &target_length))
    return -1;
  int fd = socket(family, SOCK_DGRAM, 0);
  if (fd < 0) {
    perror("sendto-denied socket");
    return -1;
  }
  errno = 0;
  int result = sendto(fd, "x", 1, 0, (struct sockaddr *)&target, target_length);
  int saved = errno;
  close(fd);
  if (result < 0) {
    errno = saved;
    return expect_error(label, result, ENETUNREACH);
  }
  fprintf(stderr, "FAIL: %s sent %d bytes, expected ENETUNREACH\n", label, result);
  return -1;
}

static int bind_denied(int family, int type, const char *address, const char *label) {
  struct sockaddr_storage target;
  socklen_t target_length;
  if (make_address(family, address, 0, &target, &target_length))
    return -1;
  int fd = socket(family, type, 0);
  if (fd < 0) {
    perror("bind-denied socket");
    return -1;
  }
  errno = 0;
  int result = bind(fd, (struct sockaddr *)&target, target_length);
  int saved = errno;
  close(fd);
  return expect_error(label, result, EADDRNOTAVAIL);
}

static int bind_allowed(int family, int type, const char *address, const char *label) {
  struct sockaddr_storage target;
  socklen_t target_length;
  if (make_address(family, address, 0, &target, &target_length))
    return -1;
  int fd = socket(family, type, 0);
  if (fd < 0) {
    perror("bind-allowed socket");
    return -1;
  }
  errno = 0;
  int result = bind(fd, (struct sockaddr *)&target, target_length);
  int saved = errno;
  close(fd);
  if (result != 0) {
    fprintf(stderr, "FAIL: %s bind returned %d errno=%d\n", label, result, saved);
    return -1;
  }
  return 0;
}

static int check_loopback(const char *host_ipv4, const char *host_ipv6) {
  int failed = 0;
  if (bind_allowed(AF_INET, SOCK_DGRAM, "127.0.0.1", "IPv4 UDP loopback") ||
      bind_denied(AF_INET, SOCK_DGRAM, host_ipv4, "IPv4 UDP excluded bind") ||
      udp_loopback(AF_INET, "127.0.0.1") ||
      connect_denied(AF_INET, SOCK_DGRAM, host_ipv4, 9, "IPv4 UDP excluded connect") ||
      sendto_denied(AF_INET, host_ipv4, 9, "IPv4 UDP excluded sendto")) {
    failed = 1;
  } else {
    puts("network IPv4 UDP bind/connect/sendto (loopback allow, host deny): PASS");
  }

  if (tcp_loopback(AF_INET, "127.0.0.1") ||
      bind_denied(AF_INET, SOCK_STREAM, host_ipv4, "IPv4 TCP excluded bind") ||
      connect_denied(AF_INET, SOCK_STREAM, host_ipv4, 9, "IPv4 TCP excluded connect")) {
    failed = 1;
  } else {
    puts("network IPv4 TCP listen/connect/accept and excluded bind/connect: PASS");
  }

  if (bind_allowed(AF_INET6, SOCK_DGRAM, "::1", "IPv6 UDP loopback") ||
      bind_allowed(AF_INET6, SOCK_STREAM, "::1", "IPv6 TCP loopback") ||
      udp_loopback(AF_INET6, "::1") || tcp_loopback(AF_INET6, "::1")) {
    failed = 1;
  } else {
    puts("network IPv6 UDP/TCP loopback bind/connect/accept: PASS");
  }

  if (bind_denied(AF_INET6, SOCK_DGRAM, host_ipv6, "IPv6 UDP excluded bind") ||
      bind_denied(AF_INET6, SOCK_STREAM, host_ipv6, "IPv6 TCP excluded bind") ||
      connect_denied(AF_INET6, SOCK_DGRAM, host_ipv6, 9, "IPv6 UDP excluded connect") ||
      connect_denied(AF_INET6, SOCK_STREAM, host_ipv6, 9, "IPv6 TCP excluded connect") ||
      sendto_denied(AF_INET6, host_ipv6, 9, "IPv6 UDP excluded sendto")) {
    failed = 1;
  } else {
    puts("network IPv6 excluded bind/connect/sendto (host address deny): PASS");
  }
  return failed ? 1 : 0;
}

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  if (!strcmp(argv[1], "none")) {
    if (check_socket_denied(AF_INET, SOCK_DGRAM, "IPv4 UDP") ||
        check_socket_denied(AF_INET, SOCK_STREAM, "IPv4 TCP") ||
        check_socket_denied(AF_INET6, SOCK_DGRAM, "IPv6 UDP") ||
        check_socket_denied(AF_INET6, SOCK_STREAM, "IPv6 TCP"))
      return 1;
    puts("network socket denial v4/v6 TCP/UDP (--net none): PASS");
    return 0;
  }

  if (strcmp(argv[1], "loopback") || argc != 4)
    return 2;
  struct in_addr ipv4;
  struct in6_addr ipv6;
  if (!parse_ipv4(argv[2], &ipv4) || inet_pton(AF_INET6, argv[3], &ipv6) != 1)
    return 2;
  return check_loopback(argv[2], argv[3]);
}
