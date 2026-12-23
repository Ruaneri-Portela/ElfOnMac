# Contribuição

[English](CONTRIBUTING.md) · **Português (BR)** · [README](README.pt-BR.md) · [Uso](docs/USAGE.pt-BR.md)

Obrigado por ajudar. O ElfOnMac é uma camada experimental de compatibilidade
Linux no macOS; correção e documentação honesta valem mais do que promessas
amplas.

## Antes de começar

- Leia o [AGENTS.md](AGENTS.md) para o mapa de arquitetura, invariantes e
  convenções de build (bilingue: EN e depois PT-BR).
- Rode `git status` primeiro. A árvore costuma ter trabalho em andamento;
  nunca descarte, faça stash ou reset das mudanças de outra pessoa.
- Leia [docs/ARCHITECTURE.pt-BR.md](docs/ARCHITECTURE.pt-BR.md) e
  [docs/COMPATIBILITY.pt-BR.md](docs/COMPATIBILITY.pt-BR.md) antes de mexer no
  runtime.

## Compilar e testar

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

As regressões de host são o portão mínimo. Os testes nativos de convidado
(smoke BusyBox, root/bind, HVF, X11/GL, OpenCL...) dão a evidência real; veja
[docs/TESTING.pt-BR.md](docs/TESTING.pt-BR.md). Sempre limite execuções do
convidado com `timeout` ou `scripts/supervise.py`. Se não conseguiu rodar os
testes nativos, diga isso na mensagem de commit ou no PR.

## Código

- Arquivos novos do runtime usam nomes descritivos em inglês `snake_case`.
- Agrupe código de runtime em `src/lib/eom/core`, `src/lib/eom/engine`, `src/lib/eom/bind`,
  `src/lib/eom/syscall`, `src/lib/eom/fs`, `src/lib/eom/net`, `src/lib/eom/sys` e
  `src/lib/eom/proc`; interfaces compartilhadas ficam em `include/`.
- Preserve nomes exportados da ABI convidada e SONAMEs de bibliotecas.
- Use o `.clang-format` e o `.editorconfig` da raiz. Formate o código que você
  tocou, não arquivos não relacionados nem headers importados.
- Mantenha os invariantes das trampolines: preserve todos os registradores/flags
  do convidado exceto o de retorno, restaure TP/FS do convidado e faça retornos
  antecipados passarem pelo cleanup de TLS.
- Comentários curtos e factuais. O código existente mistura PT e EN; prefira
  inglês para código e docs novos.

## Documentação

A documentação é bilíngue por pares e o inglês é canônico:

- `README.md` ↔ `README.pt-BR.md`
- `CONTRIBUTING.md` ↔ `CONTRIBUTING.pt-BR.md`
- `docs/<NOME>.md` ↔ `docs/<NOME>.pt-BR.md`

Atualize o espelho PT-BR na mesma mudança. Não adicione conteúdo em
redirecionamentos legados (`README-ElfOnMac.md`, `docs/ARQUITETURA.md`,
`PROCESS_STARTUP*.md` da raiz).

## Commits e pull requests

- Prefixo de subsistema no assunto: `arm64:`, `amd64:`, `loader:`, `vfs:`,
  `tests:`, `docs:`.
- Historicamente as mensagens de trabalho ARM64 são em PT-BR; os dois idiomas
  são aceitos. Descreva a mudança, os testes executados e o que não foi validado.
- Não commite saídas de build (`build/`, `build2/`, `dist/`), binários
  convidados gerados ou caches `/tmp/elfonmac_*`; confira `git status` antes.
- Mantenha o esquema de rpath `@loader_path` do CMake (`scripts/fixlibs.sh`).

## Reportando bugs

Inclua o SHA do commit, arquitetura host/convidado, versão do macOS,
binário/versão do convidado, o comando exato, comportamento esperado vs obtido
e logs com `ELFONMAC_VERBOSE=1` (e `ELFONMAC_DEBUG=1` quando útil), sempre com
timeout. Reduza o caso a um ELF pequeno ou applet do BusyBox quando possível.

## Licença

Contribuições são aceitas sob a licença [MIT](LICENSE).
