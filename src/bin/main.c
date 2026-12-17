/* Entrada do executavel ElfOnMac.
 *
 * Este arquivo e propositalmente minimo: o executavel so encaminha os
 * argumentos para a API publica da biblioteca ElfOnMacCore, onde vive
 * toda a emulacao (loader, syscalls, filesystem, processos, bindings). */
#include "elfonmac.h"

int main(int argc, const char **argv) { return eom_main(argc, argv); }
