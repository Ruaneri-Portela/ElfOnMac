/*
 * x11_window.c — aplicacao X11 Linux x86-64 nativa, sem libc e sem libX11.
 * Fala o protocolo X11 diretamente sobre o socket Unix do servidor.
 */
typedef unsigned long u64;
typedef long s64;
typedef unsigned int u32;
typedef unsigned short u16;

static s64 sys6(s64 n, s64 a0, s64 a1, s64 a2, s64 a3, s64 a4, s64 a5) {
  s64 ret = n;
  register s64 r10 __asm__("r10") = a3;
  register s64 r8 __asm__("r8") = a4;
  register s64 r9 __asm__("r9") = a5;
  __asm__ volatile("syscall\n\tnop\n\tnop\n\tnop"
                   : "+a"(ret)
                   : "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return ret;
}
static void wr(const char *s, u64 n) { sys6(1, 1, (s64)s, n, 0, 0, 0); }
static void ex(s64 c) { sys6(231, c, 0, 0, 0, 0, 0); }
static void zero(void *p, u64 n) {
  unsigned char *b = p;
  for (u64 i = 0; i < n; i++) b[i] = 0;
}
static u64 slen(const char *s) {
  u64 n = 0;
  while (s[n]) n++;
  return n;
}

static u32 ld32(const unsigned char *p) {
  return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
         ((u32)p[3] << 24);
}
static u16 ld16(const unsigned char *p) {
  return (u16)p[0] | ((u16)p[1] << 8);
}
static void st16(unsigned char *p, u16 v) { p[0] = v; p[1] = v >> 8; }
static void st32(unsigned char *p, u32 v) {
  p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

static s64 write_all(int fd, const void *buf, u64 n) {
  const unsigned char *p = buf;
  u64 done = 0;
  while (done < n) {
    s64 r = sys6(1, fd, (s64)(p + done), n - done, 0, 0, 0);
    if (r <= 0) return r;
    done += (u64)r;
  }
  return (s64)done;
}

__attribute__((force_align_arg_pointer)) void _start(void) {
  const char *display = "/tmp/.X11-unix/X0";
  wr("X11: conectando em ", 18);
  wr(display, slen(display));
  wr("\n", 1);

  /* socket(AF_UNIX=1, SOCK_STREAM=1, 0) */
  s64 fd = sys6(41, 1, 1, 0, 0, 0, 0);
  if (fd < 0) { wr("X11: socket falhou\n", 19); ex(1); }

  /* sockaddr_un Linux: uint16 family=1, caminho em +2 */
  unsigned char sa[128];
  zero(sa, sizeof(sa));
  sa[0] = 1; /* AF_UNIX */
  u64 plen = slen(display);
  for (u64 i = 0; i < plen; i++) sa[2 + i] = display[i];
  s64 rc = sys6(42, fd, (s64)sa, (s64)(2 + plen + 1), 0, 0, 0);
  if (rc < 0) { wr("X11: connect falhou\n", 20); ex(2); }

  /* handshake X11: little-endian, versao 11.0, sem autenticacao */
  unsigned char hello[12];
  zero(hello, sizeof(hello));
  hello[0] = 'l';
  hello[2] = 11;
  if (write_all((int)fd, hello, 12) != 12) {
    wr("X11: handshake falhou\n", 22); ex(3);
  }

  /* le o setup reply */
  unsigned char buf[16384];
  zero(buf, sizeof(buf));
  u64 got = 0;
  while (got < 8) {
    s64 r = sys6(0, fd, (s64)(buf + got), 8 - got, 0, 0, 0);
    if (r <= 0) { wr("X11: leitura falhou\n", 20); ex(4); }
    got += (u64)r;
  }
  if (buf[0] != 1) { wr("X11: server recusou\n", 20); ex(5); }
  u64 total = 8 + (u64)ld16(buf + 6) * 4;
  if (total > sizeof(buf)) total = sizeof(buf);
  while (got < total) {
    s64 r = sys6(0, fd, (s64)(buf + got), total - got, 0, 0, 0);
    if (r <= 0) break;
    got += (u64)r;
  }

  u32 rid_base = ld32(buf + 12);
  u16 vendor_len = ld16(buf + 24);
  u32 vendor_pad = (vendor_len + 3) & ~3u;
  u32 screens = 40 + vendor_pad + 8 * (u32)buf[29];
  u32 root = ld32(buf + screens);
  u32 visual = ld32(buf + screens + 32);
  unsigned char depth = buf[screens + 38];
  u32 wid = rid_base + 1;

  /* CreateWindow */
  unsigned char cw[40];
  zero(cw, sizeof(cw));
  cw[0] = 1;       /* opcode */
  cw[1] = depth;
  st16(cw + 2, 10); /* 40 bytes / 4 */
  st32(cw + 4, wid);
  st32(cw + 8, root);
  st16(cw + 12, 50);  /* x */
  st16(cw + 14, 50);  /* y */
  st16(cw + 16, 480); /* width */
  st16(cw + 18, 320); /* height */
  st16(cw + 20, 2);   /* border width */
  st16(cw + 22, 1);   /* InputOutput */
  st32(cw + 24, visual);
  st32(cw + 28, 0x0a);       /* CWBackPixel | CWBorderPixel */
  st32(cw + 32, 0x00c0c0c0); /* cinza */
  st32(cw + 36, 0x00000000); /* borda preta */
  if (write_all((int)fd, cw, sizeof(cw)) < 0) {
    wr("X11: CreateWindow falhou\n", 25); ex(6);
  }

  /* MapWindow */
  unsigned char mw[8];
  zero(mw, sizeof(mw));
  mw[0] = 8;       /* opcode MapWindow */
  st16(mw + 2, 2);
  st32(mw + 4, wid);
  if (write_all((int)fd, mw, sizeof(mw)) < 0) {
    wr("X11: MapWindow falhou\n", 23); ex(7);
  }

  /* CreateGC(gc = rid_base+2) com foreground vermelho */
  u32 gcid = rid_base + 2;
  unsigned char gc[20];
  zero(gc, sizeof(gc));
  gc[0] = 55;            /* CreateGC */
  st16(gc + 2, 5);       /* 20 bytes */
  st32(gc + 4, gcid);
  st32(gc + 8, wid);     /* drawable */
  st32(gc + 12, 1);      /* mask: bit 0 = foreground */
  st32(gc + 16, 0x00ff0000);
  if (write_all((int)fd, gc, sizeof(gc)) < 0) {
    wr("X11: CreateGC falhou\n", 21); ex(8);
  }

  /* PolyFillRectangle: retangulo 260x140 em (60,60) */
  unsigned char rect[20];
  zero(rect, sizeof(rect));
  rect[0] = 69;          /* PolyFillRectangle */
  st16(rect + 2, 5);
  st32(rect + 4, wid);
  st32(rect + 8, gcid);
  st16(rect + 12, 60);   /* x */
  st16(rect + 14, 60);   /* y */
  st16(rect + 16, 260);  /* width */
  st16(rect + 18, 140);  /* height */
  if (write_all((int)fd, rect, sizeof(rect)) < 0) {
    wr("X11: fill falhou\n", 18); ex(9);
  }

  wr("X11: janela mapeada (", 20);
  char hex[16];
  for (int i = 0; i < 8; i++) {
    u32 d = (wid >> (28 - 4 * i)) & 15;
    hex[i] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
  }
  wr(hex, 8);
  wr(")\n", 2);

  struct { long s, n; } ts = {12, 0};
  sys6(35, (s64)&ts, 0, 0, 0, 0, 0); /* dorme com a janela visivel */
  wr("X11: FECHANDO\n", 14);
  ex(0);
}
