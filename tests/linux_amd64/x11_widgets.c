/*
 * x11_widgets.c — aplicacao X11 Linux nativa (sem libX11) com widgets no
 * estilo Xaw: Form, Label, CommandButtons (OK/QUIT) e Status.
 * O texto e desenhado com um bitmap font 5x7 via PolyFillRectangle,
 * para nao depender de fontes do servidor X.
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
static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static u32 ld32(const unsigned char *p) {
  return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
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
static s64 read_all(int fd, void *buf, u64 n) {
  unsigned char *p = buf;
  u64 done = 0;
  while (done < n) {
    s64 r = sys6(0, fd, (s64)(p + done), n - done, 0, 0, 0);
    if (r <= 0) return r;
    done += (u64)r;
  }
  return (s64)done;
}

static u64 glyph_bits(u32 idx);

static void qfill(unsigned char *batch, u64 *plen, u32 drawable, u32 gc,
                  u16 x, u16 y, u16 w, u16 h) {
  unsigned char *r = batch + *plen;
  if (*plen + 20 > 65536) return;
  zero(r, 20);
  r[0] = 70; /* PolyFillRectangle */
  st16(r + 2, 5);
  st32(r + 4, drawable);
  st32(r + 8, gc);
  st16(r + 12, x); st16(r + 14, y);
  st16(r + 16, w); st16(r + 18, h);
  *plen += 20;
}
static void qbevel(unsigned char *batch, u64 *plen, u32 w, u32 light,
                   u32 dark, u16 x, u16 y, u16 wd, u16 ht) {
  qfill(batch, plen, w, light, x, y, wd, 2);
  qfill(batch, plen, w, light, x, y, 2, ht);
  qfill(batch, plen, w, dark, x, y + ht - 2, wd, 2);
  qfill(batch, plen, w, dark, x + wd - 2, y, 2, ht);
}
static void qtext(unsigned char *batch, u64 *plen, u32 drawable, u32 gc,
                  u16 x, u16 y, const char *s) {
  u16 cx = x;
  for (u64 i = 0; i < slen(s); i++) {
    char c = s[i];
    u32 idx;
    if (c >= 'A' && c <= 'Z') idx = (u32)(c - 'A');
    else if (c >= 'a' && c <= 'z') idx = (u32)(c - 'a');
    else if (c >= '0' && c <= '9') idx = (u32)(c - '0') + 27;
    else idx = 26;
    u64 g = glyph_bits(idx);
    for (u32 row = 0; row < 7; row++)
      for (u32 col = 0; col < 5; col++)
        if ((g >> (row * 5 + (4 - col))) & 1ULL)
          qfill(batch, plen, drawable, gc, (u16)(cx + col * 2),
                (u16)(y + row * 2), 2, 2);
    cx = (u16)(cx + 14);
  }
}

static void fill(int fd, u32 drawable, u32 gc, u16 x, u16 y, u16 w, u16 h) {
  unsigned char r[20];
  zero(r, sizeof(r));
  r[0] = 70; /* PolyFillRectangle */
  st16(r + 2, 5);
  st32(r + 4, drawable);
  st32(r + 8, gc);
  st16(r + 12, x); st16(r + 14, y);
  st16(r + 16, w); st16(r + 18, h);
  write_all(fd, r, sizeof(r));
}
static void bevel(int fd, u32 w, u32 light, u32 dark, u16 x, u16 y,
                  u16 wd, u16 ht) {
  fill(fd, w, light, x, y, wd, 2);
  fill(fd, w, light, x, y, 2, ht);
  fill(fd, w, dark, x, y + ht - 2, wd, 2);
  fill(fd, w, dark, x + wd - 2, y, 2, ht);
}

/* bitmap font 5x7: cada glifo e uma constante u64 (7 linhas x 5 bits) */
static u64 glyph_bits(u32 idx) {
  switch (idx) {
    case  0: return 0x4631fc62eULL; /* A */
    case  1: return 0x7a31f463eULL; /* B */
    case  2: return 0x3a308422eULL; /* C */
    case  3: return 0x7a318c63eULL; /* D */
    case  4: return 0x7e10f421fULL; /* E */
    case  5: return 0x4210f421fULL; /* F */
    case  6: return 0x3e31bc22eULL; /* G */
    case  7: return 0x4631fc631ULL; /* H */
    case  8: return 0x38842108eULL; /* I */
    case  9: return 0x325210847ULL; /* J */
    case 10: return 0x4654c5251ULL; /* K */
    case 11: return 0x7e1084210ULL; /* L */
    case 12: return 0x4631ad771ULL; /* M */
    case 13: return 0x46319d731ULL; /* N */
    case 14: return 0x3a318c62eULL; /* O */
    case 15: return 0x4210f463eULL; /* P */
    case 16: return 0x36558c62eULL; /* Q */
    case 17: return 0x4654f463eULL; /* R */
    case 18: return 0x78217420fULL; /* S */
    case 19: return 0x10842109fULL; /* T */
    case 20: return 0x3a318c631ULL; /* U */
    case 21: return 0x11518c631ULL; /* V */
    case 22: return 0x4775ac631ULL; /* W */
    case 23: return 0x462a22a31ULL; /* X */
    case 24: return 0x108422a31ULL; /* Y */
    case 25: return 0x7e082083fULL; /* Z */
    case 27: return 0x3a318c62eULL; /* 0 */
    case 28: return 0x38842108eULL; /* 1 (traço vertical) */
    case 29: return 0x3a108c21fULL; /* 2 */
    case 30: return 0x3a108423eULL; /* 3 */
    case 31: return 0x112a49c63ULL; /* 4 */
    case 32: return 0x3e10f423eULL; /* 5 */
    case 33: return 0x3e10f42eULL; /* 6 */
    case 34: return 0x1f8421084ULL; /* 7 */
    case 35: return 0x3e10f42eULL; /* 8 */
    case 36: return 0x3e10f421ULL; /* 9 */
    default: return 0;
  }
}
static void draw_text(int fd, u32 drawable, u32 gc, u16 x, u16 y,
                      const char *s) {
  u16 cx = x;
  for (u64 i = 0; i < slen(s); i++) {
    char c = s[i];
    u32 idx;
    if (c >= 'A' && c <= 'Z') idx = (u32)(c - 'A');
    else if (c >= 'a' && c <= 'z') idx = (u32)(c - 'a');
    else if (c >= '0' && c <= '9') idx = (u32)(c - '0') + 27;
    else idx = 26;
    u64 g = glyph_bits(idx);
    for (u32 row = 0; row < 7; row++)
      for (u32 col = 0; col < 5; col++)
        if ((g >> (row * 5 + (4 - col))) & 1ULL)
          fill(fd, drawable, gc, (u16)(cx + col * 2), (u16)(y + row * 2),
               2, 2);
    cx = (u16)(cx + 14);
  }
}

__attribute__((force_align_arg_pointer)) void _start(void) {
  const char *display = "/tmp/.X11-unix/X0";
  wr("X11: conectando em ", 18); wr(display, slen(display)); wr("\n", 1);

  s64 fd = sys6(41, 1, 1, 0, 0, 0, 0);
  if (fd < 0) { wr("socket falhou\n", 14); ex(1); }
  unsigned char sa[128];
  zero(sa, sizeof(sa)); sa[0] = 1;
  u64 plen = slen(display);
  for (u64 i = 0; i < plen; i++) sa[2 + i] = display[i];
  if (sys6(42, fd, (s64)sa, (s64)(2 + plen + 1), 0, 0, 0) < 0) {
    wr("connect falhou\n", 15); ex(2);
  }

  unsigned char hello[12];
  zero(hello, sizeof(hello)); hello[0] = 'l'; hello[2] = 11;
  write_all((int)fd, hello, 12);

  unsigned char buf[16384];
  zero(buf, sizeof(buf));
  u64 got = 0;
  while (got < 8) {
    s64 r = sys6(0, fd, (s64)(buf + got), 8 - got, 0, 0, 0);
    if (r <= 0) ex(3);
    got += (u64)r;
  }
  if (buf[0] != 1) { wr("server recusou\n", 15); ex(4); }
  u64 total = 8 + (u64)ld16(buf + 6) * 4;
  if (total > sizeof(buf)) total = sizeof(buf);
  while (got < total) {
    s64 r = sys6(0, fd, (s64)(buf + got), total - got, 0, 0, 0);
    if (r <= 0) break;
    got += (u64)r;
  }

  u32 base = ld32(buf + 12);
  u32 vpad = (ld16(buf + 24) + 3) & ~3u;
  u32 scr = 40 + vpad + 8 * (u32)buf[29];
  u32 root = ld32(buf + scr);
  u32 visual = ld32(buf + scr + 32);
  unsigned char depth = buf[scr + 38];

  u32 form = base + 1, label = base + 2, b_ok = base + 3,
      b_quit = base + 4, status = base + 5;
  u32 gc_light = base + 6, gc_dark = base + 7, gc_text = base + 8;

  /* CreateWindow: 40 bytes, mask CWBackPixel|CWBorderPixel */
  unsigned char cw[40];
  for (int i = 0; i < 5; i++) {
    u16 x = i == 0 ? 100 : (i == 3 ? 240 : 20), y = i == 0 ? 80 :
            (i == 1 ? 20 : (i == 2 ? 110 : (i == 3 ? 110 : 200)));
    u16 w = i == 0 ? 440 : (i == 1 || i == 4 ? 400 : 160);
    u16 h = i == 0 ? 320 : (i == 1 ? 60 : (i == 4 ? 90 : 50));
    u32 parent = i == 0 ? root : form;
    u32 bg = i == 4 ? 0x00e0e0e0 : 0x00c0c0c0;
    zero(cw, sizeof(cw));
    cw[0] = 1; cw[1] = depth; st16(cw + 2, 10);
    st32(cw + 4, base + 1 + (u32)i); st32(cw + 8, parent);
    st16(cw + 12, x); st16(cw + 14, y);
    st16(cw + 16, w); st16(cw + 18, h);
    st16(cw + 20, 2); st16(cw + 22, 1);
    st32(cw + 24, visual);
    st32(cw + 28, 0x0a);
    st32(cw + 32, bg);
    st32(cw + 36, 0);
    write_all((int)fd, cw, sizeof(cw));
  }

  /* CreateGC: GCForeground (bit 2) */
  for (int i = 0; i < 3; i++) {
    unsigned char g[20];
    zero(g, sizeof(g));
    g[0] = 55; st16(g + 2, 5);
    st32(g + 4, gc_light + (u32)i);
    st32(g + 8, form);
    st32(g + 12, 4);
    st32(g + 16, i == 0 ? 0xffffffff : (i == 1 ? 0x40404040 : 0x00000000));
    write_all((int)fd, g, sizeof(g));
  }

  /* eventos de botao nos botoes */
  for (int i = 0; i < 2; i++) {
    unsigned char cwa[16];
    zero(cwa, sizeof(cwa));
    cwa[0] = 2; st16(cwa + 2, 4);
    st32(cwa + 4, b_ok + (u32)i);
    st32(cwa + 8, 0x800); /* CWEventMask */
    st32(cwa + 12, 4);    /* ButtonPress */
    write_all((int)fd, cwa, sizeof(cwa));
  }

  for (int i = 0; i < 5; i++) {
    unsigned char mw[8];
    zero(mw, sizeof(mw));
    mw[0] = 8; st16(mw + 2, 2); st32(mw + 4, base + 1 + (u32)i);
    write_all((int)fd, mw, sizeof(mw));
  }

  /* desenha todos os widgets em um unico write */
  unsigned char batch[65536];
  u64 batch_len = 0;
  qbevel(batch, &batch_len, label, gc_light, gc_dark, 0, 0, 400, 60);
  qtext(batch, &batch_len, label, gc_text, 20, 10, "ELFONMAC X11 WIDGET TEST");
  qbevel(batch, &batch_len, b_ok, gc_light, gc_dark, 0, 0, 160, 50);
  qtext(batch, &batch_len, b_ok, gc_text, 55, 10, "OK");
  qbevel(batch, &batch_len, b_quit, gc_light, gc_dark, 0, 0, 160, 50);
  qtext(batch, &batch_len, b_quit, gc_text, 48, 10, "QUIT");
  qbevel(batch, &batch_len, status, gc_light, gc_dark, 0, 0, 400, 90);
  qtext(batch, &batch_len, status, gc_text, 20, 20, "CLIQUE EM OK OU QUIT");
  write_all((int)fd, batch, batch_len);

  wr("X11: widgets mapeados (Label, OK, QUIT, Status)\n", 49);

  /* event loop */
  for (;;) {
    unsigned char ev[32];
    if (read_all((int)fd, ev, 32) != 32) break;
    if (ev[0] == 4 || ev[0] == 0x84) {
      u32 w = ld32(ev + 12); /* janela do evento */
      if (w == b_ok) {
        fill((int)fd, status, gc_light, 3, 3, 394, 84);
        draw_text((int)fd, status, gc_text, 20, 20, "OK PRESSIONADO");
        wr("[evento] OK\n", 12);
      } else if (w == b_quit) {
        wr("[evento] QUIT\n", 14);
        break;
      }
    }
  }
  wr("X11: FECHANDO\n", 14);
  ex(0);
}
