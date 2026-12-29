# Inicialização de processos ELF e ABI

[English](PROCESS_STARTUP.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

Este documento descreve o loader ELF64 nativo existente. Para o caminho estático i386/PPC32/PPC64, consulte [Motores](ENGINES.pt-BR.md): classe, endianness, stack e ABI de syscall são específicas da ISA. O novo loader experimental não usa todos os recursos descritos abaixo.

Este é um mapa da implementação, não uma declaração de conformidade com a ABI Linux. As verificações de aceitação e expectativas de regressão estão descritas abaixo.

## 1. Carregamento e linkagem

1. Interpretar opções públicas de root/bind e fallback libc.
2. Resolver o caminho; validar header ELF64 little-endian, máquina, program headers, intervalos do arquivo e span limitado.
3. Mapear PT_LOAD, inicializar BSS, aplicar bias e selecionar runtime convidado. ARM64 pode entrar em PT_INTERP Linux compatível; Intel usa shims/fallback limitados, não interpretador Linux genérico.
4. Aplicar relocações suportadas, modificar pontos de instrução executáveis e definir proteções de memória. Fixups legados de ponteiros não PIE são best-effort; IFUNC/TLS não são suportados no linker mínimo.
5. Montar stack/TLS inicial e entrar no código nativo convidado.

## 2. Stack e vetor auxiliar

Stack inicial ELF64 Linux (endereços baixos para altos):

```text
argc | ponteiros argv | NULL | ponteiros envp | NULL | pares chave/valor auxv | AT_NULL
```

Alinhamento de 16 bytes. No Intel, `src/lib/eom/core/stack.c` monta vetores com tamanhos verificados, stack de 8 MiB e guard page; copia argv/envp reais e fornece AT_RANDOM, AT_EXECFN, tamanho de página, program headers, entrada e IDs virtuais. ARM64 usa entrada em assembly com stack e auxv preparados por main. Ambos obtêm AT_RANDOM de arc4random_buf. Tamanho de página informado ao convidado difere da granularidade Darwin. Capacidades de CPU e todas as entradas auxv ainda não foram completamente validadas.

## 3. Convenções de syscall

| | Linux x86-64 | Linux AArch64 |
| --- | --- | --- |
| Número | RAX | x8 |
| Argumentos | RDI, RSI, RDX, R10, R8, R9 | x0–x5 |
| Resultado | RAX | x0 |
| Retomada | syscall+2 ou cauda deslocada | svc+4 |

A syscall Linux x86 normalmente sobrescreve RCX/R11; o tradutor busca preservar estado convidado exceto retorno, não emular todos os efeitos do hardware. A ABI C host usa RCX como quarto argumento x86 e x0–x7 no ARM64. Frames emitidos, troca de TLS e adaptadores ABI mediam a diferença.

## 4. Ciclo de vida

- `clone`: ARM64 cria pthreads reais com TIDs virtuais; threads x86 permanecem experimentais. Escritas de TID pai/filho e limpeza na saída usam palavras de 32 bits.
- `execve`: argv/envp limitados, validação de máquina ELF, shebang, transporte de root/bind e credenciais. Reentrada interna não é ABI pública.
- `exit` / `exit_group`: caminhos de thread e processo distintos; semântica completa da saída da thread principal exige testes nativos.
- Sinais: numeração e estados wait Linux traduzidos; sinais de tempo real, handlers aninhados, sigreturn/contexto e alt-stack Linux completos permanecem incompletos.
- Memória: verificações por registro e alocador limitado; mremap que move/cresce e diferenças de granularidade de página são incompletos.

## 5. Critérios de validação

Use [Testes](TESTING.pt-BR.md) para regressões portáveis, rejeição ELF malformado, fixtures reais de fallback libc, root/bind e smoke tests. Exija jobs nativos das duas arquiteturas e regressões de aplicações pertinentes antes de declarar recurso validado. Veja [Compatibilidade](COMPATIBILITY.pt-BR.md).
