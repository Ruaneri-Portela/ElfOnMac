# MacRuntimeCore (MRC)

[English](MRC.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

O enum `MRC_ENGINE_UNICORN` identifica o novo motor MOM; a integração EOM estática ainda usa um caminho separado. Veja [Motores](ENGINES.pt-BR.md) para a matriz e lacunas de compartilhamento.

O MacRuntimeCore é a infraestrutura compartilhada de compatibilidade binária
consumida pela personalidade Linux (ElfOnMac, EOM) e pela personalidade Darwin
(MachOnMac, MOM). É compilado como a shared library `libmrc.dylib`, incubado
neste repositório em `src/lib/mrc/` com a API pública em C em `include/mrc/`; o
plano é separá-lo em um repositório próprio quando a API estabilizar.

## Regras

- Nenhuma política de personalidade: o MRC não conhece ELF nem Mach-O.
- API pública em C (as personalidades podem ser implementadas internamente em
  C/C++).
- Diferenças entre hosts Darwin e Linux ficam atrás de `mrc/platform.h`.
- Um componente só sai do EOM quando os testes do EOM continuam passando.

## Componentes atuais

| Componente | Arquivos | Estado |
| --- | --- | --- |
| Versão e códigos de status | `mrc/version.h`, `mrc/status.h`, `src/lib/mrc/version.c`, `status.c` | Implementado e testado |
| Diagnóstico/log | `mrc/log.h`, `src/lib/mrc/log.c` | Implementado: níveis, categorias, sink, configuração por ambiente, thread-safe |
| Plataforma host | `mrc/platform.h`, `src/lib/mrc/platform.c` | Implementado: SO/ISA/tamanho de página, relógio monotônico, deadlines saturantes |
| Descoberta de hardware | `mrc/hardware.h`, `src/lib/mrc/hardware.c` | Implementado: recursos ARM64/x86 no Darwin, fallback genérico no Linux |
| Espaço de endereçamento guest | `mrc/guest_memory.h`, `src/lib/mrc/guest_memory.c` | v0: mapeamentos guest de 4 KiB em hosts de 16 KiB, posse exclusiva de páginas host, proteção por página host; protect/unmap parciais inseguros rejeitados |
| ABI de motor de execução | `mrc/engine.h` | Somente interface (backends native/FEX/Unicorn/HVF implementam) |
| ABI de personalidade guest | `mrc/personality.h` | Somente interface (personalidades Linux e Darwin implementam) |

## Granularidade de página do guest

O Apple Silicon usa páginas host de 16 KiB enquanto as ABIs guest Linux e
Darwin usam 4 KiB. A primeira implementação do espaço de endereçamento é
deliberadamente conservadora:

- cada mapeamento possui páginas host inteiras com exclusividade;
- um mapeamento guest pode ser menor que seu intervalo host, mas nenhum outro
  mapeamento pode compartilhar essas páginas;
- a proteção é rastreada por página host, então um intervalo que cobre todos
  os bytes guest de um mapeamento em uma página pode mudar de forma
  independente;
- mudar proteção ou desmapear um intervalo que cobre apenas parte de uma
  página host falha com `MRC_ERR_UNSUPPORTED` quando afetaria vizinhos;
- endereços fixos precisam estar alinhados à página host em hosts de 16 KiB.

Verificações de software no JIT (proteção por página guest) são a próxima
camada; o comportamento atual nunca altera silenciosamente a proteção de
páginas vizinhas.

## Consumidores

- **EOM**: `src/lib/eom/sys/host_compat.c` mantém os nomes históricos
  `eom_deadline_*` e o contrato de errno, delegando a aritmética para funções
  `mrc_*`.
- **MOM**: `momcore` liga `mrc` e usa seus códigos de status, log e consultas de
  plataforma.

## Build e testes

```sh
cmake -S . -B build && cmake --build build -j4
ctest --test-dir build -R 'mrc_' --output-on-failure
```

## Próximos marcos

1. Rastreamento de proteção por página guest com hooks de invalidação do JIT.
2. Extração de thread manager, signal engine e resource manager do EOM.
3. Thunk engine e interfaces de backend de hardware.
4. Migrar para um repositório `MacRuntimeCore` próprio com ABI versionada.

## Pilha inicial compartilhada e memória

`mrc/initial_stack.h` centraliza argc, argv, envp e vetor final Linux/Darwin em 32/64 bits, LE/BE, com alinhamento e limites verificados antes das escritas. Os caminhos EOM estático Unicorn/FEX i386 e MOM Unicorn usam esse componente. O gerenciador MRC suporta recorte e divisão de mapeamentos ao desmapear páginas host inteiras, preservando proteções e metadados dos fragmentos; cortes inseguros de subpágina continuam rejeitados. A integração completa do MRC com VFS/memória das personalidades continua em aberto.

`mrc/range_map.h` também fornece um mapa limitado e ordenado de intervalos de páginas guest com divisão/proteção/remoção transacionais, coalescência, checagem de permissões no intervalo e alocação first-fit. Não guarda ponteiros host e é usado pela VM estática Unicorn do EOM.
