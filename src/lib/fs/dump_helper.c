/*
 * dumphelper.c — implementacao nativa (host) dos applets de dump de bytes.
 * Usado quando o caminho readv/TLS do convidado falha no macOS.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Retorna 1 se tratou o applet. */
int dumphelper(const char *name, int argc, char **argv) {
  int hex = 0, upper = 0;
  if (!strcmp(name, "xxd")) hex = 1;
  if (!strcmp(name, "hexdump")) { hex = 1; upper = 1; }
  if (!strcmp(name, "od")) { hex = 1; }
  if (!hex) return 0;

  /* acha o arquivo (ultimo argumento existente) ou stdin */
  const char *path = NULL;
  for (int i = 1; i < argc; i++)
    if (argv[i] && argv[i][0] != '-' && strcmp(argv[i], "stdin")) path = argv[i];
  /* --help nao deve consumir stdin (ex.: sweep de applets) */
  for (int i = 1; i < argc; i++)
    if (argv[i] && !strcmp(argv[i], "--help")) return 1;

  FILE *f = path ? fopen(path, "rb") : stdin;
  if (!f) {
    fprintf(stderr, "%s: %s: No such file or directory\n", name, path);
    return 1;
  }

  unsigned char buf[16];
  size_t n, off = 0;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
    if (!strcmp(name, "od")) {
      printf("%07lo", (unsigned long)off);
      for (size_t i = 0; i < 16; i++) {
        if (i < n) printf(" %02x", buf[i]);
        else printf("   ");
      }
      printf("\n");
    } else {
      printf("%08lx:", (unsigned long)off);
      for (size_t i = 0; i < 16; i++)
        printf(i < n ? " %02x" : "   ", buf[i]);
      printf("  ");
      for (size_t i = 0; i < n; i++) {
        unsigned char c = buf[i];
        putchar(c >= 32 && c < 127 ? c : '.');
      }
      putchar('\n');
    }
    off += n;
  }
  if (!strcmp(name, "xxd") || !strcmp(name, "hexdump"))
    printf("%08lx\n", (unsigned long)off);
  if (f != stdin) fclose(f);
  return 1;
}
