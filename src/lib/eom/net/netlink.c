/*
 * netlink.c -- emulacao minima de sockets AF_NETLINK (NETLINK_ROUTE) para
 * os applets ip/ifconfig do BusyBox. O macOS nao tem netlink: usamos um
 * socketpair AF_UNIX. O pedido do convidado e lido do lado par e uma
 * resposta rtnetlink equivalente e sintetizada a partir de getifaddrs()
 * e da tabela de rotas do kernel.
 */
#include "eom/elfonmac.h"
#include "eom/linuxfs.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>

#define NL_TABLE 1024
static int g_nl_peer[NL_TABLE]; /* fd do convidado -> fd par */
/* Bytes de resposta escritos no par e ainda nao consumidos pelo convidado:
 * o "peek+trunc" do libnetlink usa isso (o Darwin devolve 0 no recvmsg). */
static size_t g_nl_pending[NL_TABLE];
size_t nl_pending(int fd) {
  return fd >= 0 && fd < NL_TABLE ? g_nl_pending[fd] : 0;
}
void nl_consumed(int fd, size_t n) {
  if (fd < 0 || fd >= NL_TABLE) return;
  if (n <= g_nl_pending[fd]) g_nl_pending[fd] -= n;
  else g_nl_pending[fd] = 0;
}

int nl_is_fd(int fd) {
  return fd >= 0 && fd < NL_TABLE && g_nl_peer[fd] > 0;
}

int nl_socket(void) {
  int sv[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
    return -1;
  g_nl_peer[sv[0]] = sv[1];
  return sv[0];
}

int nl_close(int fd) {
  if (!nl_is_fd(fd))
    return -1;
  g_nl_pending[fd] = 0;
  close(g_nl_peer[fd]);
  g_nl_peer[fd] = 0;
  return close(fd);
}

/* ------------------------------------------------------------------ */
/*  Constantes rtnetlink (Linux uapi)                                  */
/* ------------------------------------------------------------------ */
#define NLMSG_NOOP 1
#define NLMSG_ERROR 2
#define NLMSG_DONE 3

#define RTM_NEWLINK 16
#define RTM_GETLINK 18
#define RTM_NEWADDR 20
#define RTM_GETADDR 22
#define RTM_NEWROUTE 24
#define RTM_GETROUTE 26
#define RTM_NEWNEIGH 28
#define RTM_GETNEIGH 30
#define RTM_NEWRULE 32
#define RTM_GETRULE 34

#define NLM_F_REQUEST 0x01
#define NLM_F_MULTI 0x02
#define NLM_F_ACK 0x04
#define NLM_F_DUMP 0x300

#define IFLA_ADDRESS 1
#define IFLA_BROADCAST 2
#define IFLA_IFNAME 3
#define IFLA_MTU 4
#define IFLA_QDISC 6
#define IFLA_STATS 7
#define IFLA_OPERSTATE 16
#define IFLA_LINKMODE 17
#define IFLA_TXQLEN 13

#define IFA_ADDRESS 1
#define IFA_LOCAL 2
#define IFA_LABEL 3
#define IFA_BROADCAST 4
#define IFA_CACHEINFO 6

#define NDA_DST 1
#define NDA_LLADDR 2

#define NUD_INCOMPLETE 0x01
#define NUD_REACHABLE 0x02

struct ndmsg {
  uint8_t ndm_family, ndm_pad1;
  uint16_t ndm_pad2;
  int32_t ndm_ifindex;
  uint16_t ndm_state;
  uint8_t ndm_flags, ndm_type;
};

#define RTA_DST 1
#define RTA_GATEWAY 5
#define RTA_OIF 4
#define FRA_PRIORITY 6
#define FRA_TABLE 15

#define IFF_UP 0x1
#define IFF_BROADCAST 0x2
#define IFF_LOOPBACK 0x8
#define IFF_RUNNING 0x40
#define IFF_MULTICAST 0x1000

#define ARPHRD_ETHER 1
#define ARPHRD_LOOPBACK 772

struct nlmsghdr {
  uint32_t nlmsg_len;
  uint16_t nlmsg_type;
  uint16_t nlmsg_flags;
  uint32_t nlmsg_seq;
  uint32_t nlmsg_pid;
};
struct nlmsgerr {
  int error;
  struct nlmsghdr msg;
};
struct ifinfomsg {
  uint8_t ifi_family, __pad;
  uint16_t ifi_type;
  int32_t ifi_index;
  uint32_t ifi_flags, ifi_change;
};
struct ifaddrmsg {
  uint8_t ifa_family, ifa_prefixlen, ifa_flags, ifa_scope;
  uint32_t ifa_index;
};
struct rtmsg {
  uint8_t rtm_family, rtm_dst_len, rtm_src_len, rtm_tos;
  uint8_t rtm_table, rtm_protocol, rtm_scope, rtm_type;
  uint32_t rtm_flags;
};
struct fib_rule_hdr {
  uint8_t family, dst_len, src_len, tos;
  uint8_t table, res1, res2, action;
  uint32_t flags;
};
struct rtattr {
  uint16_t rta_len, rta_type;
};

#define NLMSG_ALIGN4(x) (((x) + 3u) & ~3u)
#define RTA_ALIGN(x) NLMSG_ALIGN4(x)

typedef struct {
  unsigned char b[65536];
  size_t n;
} nlbuf;

static size_t nl_put_hdr(nlbuf *o, uint16_t type, uint16_t flags, uint32_t seq,
                         uint32_t pid) {
  size_t at = o->n;
  struct nlmsghdr *h = (struct nlmsghdr *)(o->b + o->n);
  memset(h, 0, sizeof(*h));
  h->nlmsg_type = type;
  h->nlmsg_flags = flags;
  h->nlmsg_seq = seq;
  h->nlmsg_pid = pid;
  o->n += sizeof(*h);
  return at;
}

static void nl_finish(nlbuf *o, size_t at) {
  struct nlmsghdr *h = (struct nlmsghdr *)(o->b + at);
  h->nlmsg_len = (uint32_t)(o->n - at);
  if (getenv("ELFONMAC_DEBUG"))
    fprintf(stderr, "[DBG] nlmsg type=%d len=%u seq=%u pid=%u\n",
            h->nlmsg_type, h->nlmsg_len, h->nlmsg_seq, h->nlmsg_pid);
  while (o->n & 3)
    o->b[o->n++] = 0;
}

static void put_raw(nlbuf *o, const void *p, size_t n) {
  if (o->n + n > sizeof(o->b))
    return;
  memcpy(o->b + o->n, p, n);
  o->n += n;
}

static void put_attr(nlbuf *o, uint16_t type, const void *data, size_t len) {
  struct rtattr a;
  a.rta_type = type;
  a.rta_len = (uint16_t)(sizeof(a) + len);
  put_raw(o, &a, sizeof(a));
  put_raw(o, data, len);
  while (o->n & 3)
    o->b[o->n++] = 0;
}

static void put_str_attr(nlbuf *o, uint16_t type, const char *s) {
  put_attr(o, type, s, strlen(s) + 1);
}

static void put_u32_attr(nlbuf *o, uint16_t type, uint32_t v) {
  put_attr(o, type, &v, 4);
}

/* ------------------------------------------------------------------ */
/*  Geradores                                                          */
/* ------------------------------------------------------------------ */
static void gen_links(nlbuf *o, uint32_t seq, uint32_t pid) {
  struct ifaddrs *ifap = NULL;
  if (!(ifap = lfs_ifaddrs()))
    return;
  char seen[64][32];
  int nseen = 0;
  for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
    int dup = 0;
    for (int k = 0; k < nseen; k++)
      if (!strcmp(seen[k], i->ifa_name))
        dup = 1;
    if (dup)
      continue;
    if (!lfs_iface_allowed(i->ifa_name))
      continue;
    if (nseen < 64 && i->ifa_name) {
      snprintf(seen[nseen], sizeof(seen[nseen]), "%s", i->ifa_name);
      nseen++;
    }
    unsigned idx = if_nametoindex(i->ifa_name);
    if (!idx)
      continue;
    int is_lo = (i->ifa_flags & IFF_LOOPBACK) != 0;
    size_t at = nl_put_hdr(o, RTM_NEWLINK, NLM_F_MULTI, seq, pid);
    struct ifinfomsg ii;
    memset(&ii, 0, sizeof(ii));
    ii.ifi_family = AF_UNSPEC;
    ii.ifi_type = (uint16_t)(is_lo ? ARPHRD_LOOPBACK : ARPHRD_ETHER);
    ii.ifi_index = (int32_t)idx;
    uint32_t fl = 0;
    if (i->ifa_flags & IFF_UP) fl |= IFF_UP;
    if (i->ifa_flags & IFF_BROADCAST) fl |= IFF_BROADCAST;
    if (i->ifa_flags & IFF_LOOPBACK) fl |= IFF_LOOPBACK;
    if (i->ifa_flags & IFF_RUNNING) fl |= IFF_RUNNING;
    if (i->ifa_flags & IFF_MULTICAST) fl |= IFF_MULTICAST;
    ii.ifi_flags = fl;
    ii.ifi_change = 0xffffffffu;
    put_raw(o, &ii, sizeof(ii));
    put_str_attr(o, IFLA_IFNAME, i->ifa_name);
    put_u32_attr(o, IFLA_MTU, 1500);
    put_u32_attr(o, IFLA_TXQLEN, 1000);
    put_str_attr(o, IFLA_QDISC, "fq_codel");
    unsigned char oper = (fl & IFF_UP) ? 6 : 2; /* UP / DOWN */
    put_attr(o, IFLA_OPERSTATE, &oper, 1);
    unsigned char lm = 0;
    put_attr(o, IFLA_LINKMODE, &lm, 1);
    for (struct ifaddrs *j = ifap; j; j = j->ifa_next) {
      if (strcmp(j->ifa_name, i->ifa_name) || !j->ifa_addr ||
          j->ifa_addr->sa_family != AF_LINK)
        continue;
      struct sockaddr_dl *dl = (struct sockaddr_dl *)j->ifa_addr;
      if (dl->sdl_alen > 0 && dl->sdl_alen <= 20) {
        put_attr(o, IFLA_ADDRESS, LLADDR(dl), (size_t)dl->sdl_alen);
        if (!is_lo)
          put_attr(o, IFLA_BROADCAST, LLADDR(dl), (size_t)dl->sdl_alen);
      }
      break;
    }
    if (is_lo) {
      unsigned char zero[6] = {0};
      put_attr(o, IFLA_ADDRESS, zero, 6);
    }
    nl_finish(o, at);
  }
}

static void gen_addrs(nlbuf *o, uint32_t seq, uint32_t pid) {
  struct ifaddrs *ifap = NULL;
  if (!(ifap = lfs_ifaddrs()))
    return;
  for (struct ifaddrs *i = ifap; i; i = i->ifa_next) {
    if (!i->ifa_addr || !i->ifa_netmask)
      continue;
    if (!lfs_iface_allowed(i->ifa_name))
      continue;
    int fam = i->ifa_addr->sa_family;
    if (fam != AF_INET && fam != AF_INET6)
      continue;
    unsigned idx = if_nametoindex(i->ifa_name);
    if (!idx)
      continue;
    size_t alen = fam == AF_INET ? 4 : 16;
    unsigned char *ab = fam == AF_INET
                            ? (unsigned char *)&((struct sockaddr_in *)i->ifa_addr)->sin_addr
                            : (unsigned char *)&((struct sockaddr_in6 *)i->ifa_addr)->sin6_addr;
    unsigned char *mb = fam == AF_INET
                            ? (unsigned char *)&((struct sockaddr_in *)i->ifa_netmask)->sin_addr
                            : (unsigned char *)&((struct sockaddr_in6 *)i->ifa_netmask)->sin6_addr;
    int plen = 0;
    for (size_t k = 0; k < alen; k++)
      for (int bit = 7; bit >= 0; bit--)
        if (mb[k] & (1u << bit))
          plen++;
    size_t at = nl_put_hdr(o, RTM_NEWADDR, NLM_F_MULTI, seq, pid);
    struct ifaddrmsg ia;
    memset(&ia, 0, sizeof(ia));
    /* o convidado fala Linux: AF_INET6 e 10, no Darwin e 30 */
    ia.ifa_family = (uint8_t)(fam == AF_INET6 ? 10 : 2);
    ia.ifa_prefixlen = (uint8_t)plen;
    ia.ifa_scope = (i->ifa_flags & IFF_LOOPBACK) ? 254 /* host */ : 0;
    ia.ifa_index = idx;
    put_raw(o, &ia, sizeof(ia));
    put_attr(o, IFA_LOCAL, ab, alen);
    put_attr(o, IFA_ADDRESS, ab, alen);
    put_str_attr(o, IFA_LABEL, i->ifa_name);
    if (i->ifa_broadaddr && fam == AF_INET &&
        (i->ifa_flags & IFF_BROADCAST))
      put_attr(o, IFA_BROADCAST,
               &((struct sockaddr_in *)i->ifa_broadaddr)->sin_addr, 4);
    nl_finish(o, at);
  }
}

#define EOM_SA_ALIGN(x) (((x) + 3u) & ~3u)

/* O kernel do macOS guarda o ifindex embutido no 2o word dos enderecos
 * link-local IPv6 (hack KAME); o Linux nao mostra isso. */
static void clear_embedded_scope(unsigned char *a, int alen) {
  if (alen == 16 && a[0] == 0xfe && (a[1] & 0xc0) == 0x80) {
    a[2] = 0;
    a[3] = 0;
  }
}

static void gen_routes(nlbuf *o, uint32_t seq, uint32_t pid) {
  int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_DUMP, 0};
  size_t need = 0;
  if (sysctl(mib, 6, NULL, &need, NULL, 0) < 0 || need == 0)
    return;
  char *buf = malloc(need);
  if (!buf)
    return;
  if (sysctl(mib, 6, buf, &need, NULL, 0) < 0) {
    free(buf);
    return;
  }
  char *endbuf = buf + need;
  for (char *p = buf; p + sizeof(struct rt_msghdr) <= endbuf;) {
    struct rt_msghdr *rtm = (struct rt_msghdr *)p;
    if (rtm->rtm_msglen < sizeof(*rtm) || p + rtm->rtm_msglen > endbuf)
      break;
    /* sockaddrs na ordem dos bits de rtm_addrs */
    struct sockaddr *dst = NULL, *gw = NULL, *mask = NULL;
    struct sockaddr *sa = (struct sockaddr *)(rtm + 1);
    char *q = (char *)sa;
    for (int bit = 0; bit < 32; bit++) {
      if (!(rtm->rtm_addrs & (1 << bit)))
        continue;
      struct sockaddr *cur = (struct sockaddr *)q;
      if (cur->sa_len == 0)
        break;
      if (bit == 0) dst = cur;       /* RTAX_DST */
      if (bit == 1) gw = cur;        /* RTAX_GATEWAY */
      if (bit == 2) mask = cur;      /* RTAX_NETMASK */
      q += EOM_SA_ALIGN(cur->sa_len);
      if (q > p + rtm->rtm_msglen)
        break;
    }
    p += rtm->rtm_msglen;
    int fam = dst ? dst->sa_family : AF_UNSPEC;
    if (fam != AF_INET && fam != AF_INET6)
      continue;
    char ifname[IFNAMSIZ] = {0};
    if (rtm->rtm_index)
      if_indextoname(rtm->rtm_index, ifname);
    if (!lfs_iface_allowed(ifname))
      continue;
    int alen = fam == AF_INET ? 4 : 16;
    size_t at = nl_put_hdr(o, RTM_NEWROUTE, NLM_F_MULTI, seq, pid);
    struct rtmsg rm;
    memset(&rm, 0, sizeof(rm));
    rm.rtm_family = (uint8_t)(fam == AF_INET6 ? 10 : 2); /* numeracao Linux */
    rm.rtm_table = 254; /* main */
    rm.rtm_protocol = 4;
    rm.rtm_scope = (rtm->rtm_flags & RTF_GATEWAY) ? 0 : 253;
    rm.rtm_type = (rtm->rtm_flags & RTF_REJECT) ? 7 : 1; /* unicast */
    (void)0;
    unsigned char *d = NULL;
    int plen = 0;
    if (dst) {
      d = fam == AF_INET
              ? (unsigned char *)&((struct sockaddr_in *)dst)->sin_addr
              : (unsigned char *)&((struct sockaddr_in6 *)dst)->sin6_addr;
      if (fam == AF_INET6) clear_embedded_scope(d, alen);
      if (fam == AF_INET) {
        /* o netmask vem truncado: sa_len = 4 + bytes significativos */
        plen = mask && mask->sa_len > 4 ? ((int)mask->sa_len - 4) * 8 : 32;
        if (!mask) plen = 32;
      } else if (mask && mask->sa_len >= 24) {
        unsigned char *mb =
            (unsigned char *)&((struct sockaddr_in6 *)mask)->sin6_addr;
        plen = 0;
        for (int k = 0; k < 16; k++) {
          unsigned char byte = mb[k];
          for (int bit = 7; bit >= 0; bit--) {
            if (byte & (1u << bit)) plen++;
            else goto mask_done;
          }
        }
      mask_done:;
      } else {
        plen = 128;
      }
      int zero = 1;
      for (int k = 0; k < alen; k++)
        if (d[k]) { zero = 0; break; }
      rm.rtm_dst_len = zero ? 0 : (uint8_t)plen;
    }
    put_raw(o, &rm, sizeof(rm));
    if (d) {
      int zero = 1;
      for (int k = 0; k < alen; k++)
        if (d[k]) { zero = 0; break; }
      if (!zero)
        put_attr(o, RTA_DST, d, alen);
    }
    if (gw && gw->sa_family == fam) {
      unsigned char *g =
          fam == AF_INET
              ? (unsigned char *)&((struct sockaddr_in *)gw)->sin_addr
              : (unsigned char *)&((struct sockaddr_in6 *)gw)->sin6_addr;
      if (fam == AF_INET6) clear_embedded_scope(g, alen);
      int zero = 1;
      for (int k = 0; k < alen; k++)
        if (g[k]) { zero = 0; break; }
      if (!zero)
        put_attr(o, RTA_GATEWAY, g, alen);
    }
    if (rtm->rtm_index)
      put_u32_attr(o, RTA_OIF, (uint32_t)rtm->rtm_index);
    nl_finish(o, at);
  }
  free(buf);
}

static void gen_neigh(nlbuf *o, uint32_t seq, uint32_t pid, uint16_t family) {
  int fams[2], nfam = 0;
  if (family == 0 || family == 2) fams[nfam++] = AF_INET;
  if (family == 0 || family == 10) fams[nfam++] = AF_INET6;
  for (int fi = 0; fi < nfam; fi++) {
    int fam = fams[fi];
    int mib[6] = {CTL_NET, PF_ROUTE, 0, fam, NET_RT_FLAGS, RTF_LLINFO};
    size_t need = 0;
    if (sysctl(mib, 6, NULL, &need, NULL, 0) < 0 || !need) continue;
    char *buf = malloc(need);
    if (!buf) continue;
    if (sysctl(mib, 6, buf, &need, NULL, 0) < 0) { free(buf); continue; }
    char *endbuf = buf + need;
    for (char *p = buf; p + sizeof(struct rt_msghdr) <= endbuf;) {
      struct rt_msghdr *rtm = (struct rt_msghdr *)p;
      if (rtm->rtm_msglen < sizeof(*rtm) || p + rtm->rtm_msglen > endbuf)
        break;
      struct sockaddr *dst = NULL, *gw = NULL;
      char *q = (char *)(rtm + 1);
      for (int bit = 0; bit < 32; bit++) {
        if (!(rtm->rtm_addrs & (1 << bit))) continue;
        struct sockaddr *cur = (struct sockaddr *)q;
        if (!cur->sa_len) break;
        if (bit == 0) dst = cur;      /* RTAX_DST */
        if (bit == 1) gw = cur;       /* RTAX_GATEWAY */
        q += EOM_SA_ALIGN(cur->sa_len);
        if (q > p + rtm->rtm_msglen) break;
      }
      p += rtm->rtm_msglen;
      if (!dst || !gw || gw->sa_family != AF_LINK) continue;
      struct sockaddr_dl *dl = (struct sockaddr_dl *)gw;
      unsigned alen = dl->sdl_alen > 6 ? 6 : dl->sdl_alen;
      unsigned char lla[6] = {0};
      if (alen) memcpy(lla, LLADDR(dl), alen);
      unsigned idx = (unsigned)rtm->rtm_index;
      unsigned char addr[16];
      size_t addrlen;
      if (fam == AF_INET) {
        addrlen = 4;
        memcpy(addr, &((struct sockaddr_in *)dst)->sin_addr, 4);
      } else {
        struct sockaddr_in6 *d6 = (struct sockaddr_in6 *)dst;
        addrlen = 16;
        memcpy(addr, &d6->sin6_addr, 16);
        /* O macOS embute o indice da interface nos bytes 2-3 dos
         * enderecos link-local e costuma marcar rtm_index = lo0. */
        unsigned scope = d6->sin6_scope_id;
        if (!scope && addr[0] == 0xfe && (addr[1] & 0xc0) == 0x80) {
          scope = ((unsigned)addr[2] << 8) | addr[3];
          addr[2] = addr[3] = 0;
        }
        if (scope) idx = scope;
      }
      char ifname[IFNAMSIZ] = {0};
      if (!idx || !if_indextoname(idx, ifname) || !lfs_iface_allowed(ifname))
        continue;
      size_t at = nl_put_hdr(o, RTM_NEWNEIGH, NLM_F_MULTI, seq, pid);
      struct ndmsg nd;
      memset(&nd, 0, sizeof(nd));
      nd.ndm_family = (uint8_t)(fam == AF_INET6 ? 10 : 2);
      nd.ndm_ifindex = (int32_t)idx;
      nd.ndm_state = alen ? NUD_REACHABLE : NUD_INCOMPLETE;
      put_raw(o, &nd, sizeof(nd));
      put_attr(o, NDA_DST, addr, addrlen);
      if (alen) put_attr(o, NDA_LLADDR, lla, alen);
      nl_finish(o, at);
    }
    free(buf);
  }
}

static void gen_rules(nlbuf *o, uint32_t seq, uint32_t pid) {
  static const struct {
    uint32_t priority;
    uint8_t table;
  } rules[] = {{0, 255}, {32766, 254}, {32767, 253}};
  for (size_t i = 0; i < sizeof(rules) / sizeof(rules[0]); i++) {
    struct fib_rule_hdr frh;
    memset(&frh, 0, sizeof(frh));
    frh.family = AF_INET;
    frh.table = rules[i].table;
    frh.action = 1; /* FR_ACT_TO_TBL */
    size_t at = nl_put_hdr(o, RTM_NEWRULE, NLM_F_MULTI, seq, pid);
    put_raw(o, &frh, sizeof(frh));
    put_u32_attr(o, FRA_PRIORITY, rules[i].priority);
    put_u32_attr(o, FRA_TABLE, rules[i].table);
    nl_finish(o, at);
  }
}

/* ------------------------------------------------------------------ */
/*  Processamento do pedido                                            */
/* ------------------------------------------------------------------ */
/* One sendto may carry several netlink messages (common in dumps); the
 * kernel answers each one, so a single response would leave the next
 * recv blocking forever. */
static int nl_respond(int peer, const struct nlmsghdr *h) {
  /* O kernel responde com nlmsg_pid = port id do solicitante (o que
   * getsockname devolveu), nao com o valor (0) do pedido. */
  uint32_t pid = (uint32_t)getpid();
  nlbuf o;
  memset(&o, 0, sizeof(o));
  int done = 0;
  if (h->nlmsg_type == RTM_GETLINK) {
    gen_links(&o, h->nlmsg_seq, pid);
    done = 1;
  } else if (h->nlmsg_type == RTM_GETADDR) {
    gen_addrs(&o, h->nlmsg_seq, pid);
    done = 1;
  } else if (h->nlmsg_type == RTM_GETROUTE) {
    gen_routes(&o, h->nlmsg_seq, pid);
    done = 1;
  } else if (h->nlmsg_type == RTM_GETNEIGH) {
    uint16_t family = 0;
    if (h->nlmsg_len >= sizeof(*h) + sizeof(struct ndmsg))
      family = ((const struct ndmsg *)(h + 1))->ndm_family;
    gen_neigh(&o, h->nlmsg_seq, pid, family);
    done = 1;
  } else if (h->nlmsg_type == RTM_GETRULE) {
    gen_rules(&o, h->nlmsg_seq, pid);
    done = 1;
  }
  if (!done) {
    /* resposta de erro: -EOPNOTSUPP */
    size_t at = nl_put_hdr(&o, NLMSG_ERROR, 0, h->nlmsg_seq, pid);
    struct nlmsgerr e;
    memset(&e, 0, sizeof(e));
    e.error = -95;
    e.msg = *h;
    put_raw(&o, &e, sizeof(e));
    nl_finish(&o, at);
  } else {
    size_t at = nl_put_hdr(&o, NLMSG_DONE, NLM_F_MULTI, h->nlmsg_seq, pid);
    /* O dump do kernel carrega o status final em NLMSG_DONE; o libnetlink
     * do iproute2 exige esse inteiro ("DONE truncated"). */
    int done_status = 0;
    put_raw(&o, &done_status, sizeof(done_status));
    nl_finish(&o, at);
  }
  if (o.n && getenv("ELFONMAC_DEBUG")) {
    fprintf(stderr, "[DBG] nl reply %zu:", o.n);
    for (size_t i = 0; i < o.n && i < 256; i++)
      fprintf(stderr, " %02x", o.b[i]);
    fprintf(stderr, "\n");
  }
  if (o.n) {
    /* SOCK_STREAM may accept only part of a large dump. */
    size_t off = 0;
    while (off < o.n) {
      ssize_t w = write(peer, o.b + off, o.n - off);
      if (w <= 0) {
        if (getenv("ELFONMAC_DEBUG") && !w)
          fprintf(stderr, "[DBG] nl: write(peer=%d, %zu) falhou errno=%d\n", peer,
                  o.n, errno);
        return -9;
      }
      off += (size_t)w;
    }
    if (getenv("ELFONMAC_DEBUG")) fprintf(stderr,"[DBG] nl sent %zu to peer %d\n",o.n,peer);
  }
  return (int)o.n;
}

long nl_sendto(int fd, const void *buf, size_t len) {
  int peer = g_nl_peer[fd];
  if (peer <= 0)
    return -9;
  const uint8_t *p = buf;
  size_t left = len;
  while (left >= sizeof(struct nlmsghdr)) {
    const struct nlmsghdr *h = (const struct nlmsghdr *)p;
    if (getenv("ELFONMAC_DEBUG"))
      fprintf(stderr, "[DBG] nl request type=%u len=%u flags=%x left=%zu\n",
              h->nlmsg_type, h->nlmsg_len, h->nlmsg_flags, left);
    if (h->nlmsg_len < sizeof(*h) || h->nlmsg_len > left)
      break;
    int r = nl_respond(peer, h);
    if (r < 0)
      return r;
    g_nl_pending[fd] += (size_t)r;
    size_t step = NLMSG_ALIGN4(h->nlmsg_len);
    /* The last request may omit alignment padding (glibc RTM_GETADDR). */
    if (step >= left)
      break;
    p += step;
    left -= step;
  }
  return (long)len;
}

long nl_getsockname(void *sa, int *salen) {
  if (!sa || !salen)
    return 0;
  if (*salen >= 12) {
    unsigned char *p = sa;
    memset(p, 0, 12);
    *(uint16_t *)p = 16; /* AF_NETLINK */
    *(uint32_t *)(p + 4) = (uint32_t)getpid();
    *salen = 12;
  }
  return 0;
}
