#ifndef ELFONMAC_NETHELPER_H
#define ELFONMAC_NETHELPER_H
/* Executa um utilitario de rede nativo do macOS e escreve a saida no fd. */
void elf_nethelper(int fd, const char *const args[]);
#endif
