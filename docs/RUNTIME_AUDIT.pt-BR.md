# Auditoria de compatibilidade — 2026-12-17

[English](RUNTIME_AUDIT.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

**Registro histórico.** A matriz atual e novos caminhos de execução estão em [Motores](ENGINES.pt-BR.md).

Base: `b7e00f43ce7a2b3f4ce202fd4d46b4cbfc26ffa3`. Revisão de código e correções pontuais; não é validação nativa completa.

## Alterações
- open/stat/lstat legados Intel passam pelos hooks Linux compartilhados, com resolução de raiz e tradução de erros.
- Corrigidos os bits de diretório e no-follow de F_GETFL AArch64, com regressão conforme os flags reportados pelo host.
- Validação de flags de socket/accept4 antes da criação/aceitação. Configuração de descritores com checagem de erros, fechamento em falha e preservação de errno. socketpair publica descritores apenas em sucesso. Netlink sintético permanece separado. O fallback fcntl Darwin não é atômico perante fork/exec concorrente.
- Helper compartilhado no fallback pipe2, com testes portáveis.
- Mais testes de shell e diagnóstico de stdout/stderr em timeout.

- Traduz flags de mensagem de socket nos caminhos send/recv, testa nonblocking/peek via socketpair, rejeita IPv4/IPv6 curtos e preserva comprimento total do sockaddr truncado.

## Pipeline
CLI -> validação ELF64 / mapeamento PT_LOAD -> interpretador ou linker mínimo / shims -> stack inicial e TLS -> patch de syscalls por arquitetura -> execução nativa -> trampoline troca contexto para host -> dispatcher Linux -> adaptadores FS/processos/VM/rede/gráficos -> APIs Darwin (algumas primitivas privadas permanecem) -> retorno Linux e restauração do contexto convidado. Fork/exec e sinais possuem ciclos adicionais.

## Evidência e pendências
CI nativo histórico 49546936923 (commit c7eca8c7cefc81fdf5f3d4e92eae034f0f1cc952): Intel passou; ARM64 compilou, passou 7 testes host, ELF inválido e fixtures libc/bind, depois travou no pipeline BusyBox após echo/uname. CI portável 49546936927 passou nesse commit histórico. Alterações atuais exigem novo CI; execução nativa indisponível ao revisor.

P0: reproduzir pipeline BusyBox e substituição fish; isolar fork/pipe/dup/close/wait e corrupção de sinais/TLS; manter testes falhando até corrigir. Validar casos restantes de caminho Unix e endereços não suportados; testar SSH em loopback com rootfs descartável, host keys, chave autorizada, sessão e limpeza. Sem alegação de SSH ponta a ponta.
P1: futex compartilhado, threads e registradores Intel, ELF dinâmico TLS/IFUNC/versionamento, granularidade de VM, job control, ciclo de descritores virtuais e errno. Auditar hooks legados duplicados antes de remover. Testar glibc/musl reais.
P2: ampliar VFS/proc/dev, mensagens auxiliares de rede e poll, gráficos, recursos e matriz de aplicações nas duas arquiteturas.

Não oferece VM, tradução de CPU nem isolamento de segurança. Use apenas guests confiáveis. Consulte ARCHITECTURE.pt-BR.md e COMPATIBILITY.pt-BR.md.

## Continuação: espera por eventos e ciclo de descritores de sinais

- Helper de deadline monotônico com aritmética saturada e arredondamento de poll para cima; timespec inválido é rejeitado.
- Slices de signalfd limitados a 10 ms, término de pselect com timeout e ausência de nova espera bloqueante após eventos epoll.
- Cópia somente da extensão Linux ELF64 de fd_set para conjuntos locais; nfds acima de FD_SETSIZE é rejeitado. pselect usa máscara atômica via API nativa.
- poll Intel legado usa caminho compartilhado; ppoll/epoll ainda possuem substituição de máscara não atômica no fallback e exigem testes nativos.
- Fechamento do writer interno na última referência signalfd, validação de flags e checagem de erros na configuração dos pipes.
- Testes portáveis de timespec inválido, overflow e arredondamento. Resultados nativos de event loop e shell continuam pendentes.

Uma fixture ELF freestanding nas duas arquiteturas testa syscalls reais signalfd, pselect6, ppoll, pipe e epoll no CI nativo. É uma barreira de regressão, não um resultado aprovado antes de executar o workflow.

## Continuação na main

Os dois PRs foram mesclados preservando o bootstrap PT_INTERP do HVF. O fallback nativo memfd valida nomes/flags e respeita CLOEXEC; sealing e hugetlb seguem não suportados. fallocate modo 0 não reduz arquivos existentes e outros modos retornam EOPNOTSUPP; reserva física segue pendente. epoll_create1 valida flags. HVF ganha ppoll de descritores virtuais sem máscaras de sinais e corrige flags de diretórios no rootfs. Fixtures portáveis e de hardware cobrem os caminhos; validação nativa permanece pendente.

## 2026-12-18: revisão da fronteira do dispatcher comum

HVF converte explicitamente as chamadas suportadas, valida permissões e strings, copia iovecs sem alterar o convidado e resolve descritores antes de hooks compartilhados. Chamadas desconhecidas retornam ENOSYS. Native valida flags de eventfd, duplica metadados de semáforo, valida getrandom e corrige limites do parser e argumentos do convidado. Opções HVF não suportadas falham em vez de serem ignoradas. Fixtures cobrem ponteiros inválidos e iovecs preservados. Validação em hardware pendente.

## Continuação: ABI poll, relógios e arquivos

Tradução compartilhada de bits poll preserva fd/events e converte prontidão nos dois motores, sem sondar sockets no diagnóstico. lseek traduz SEEK_DATA/HOLE. Relógios rejeitam IDs/flags e timespec inválidos; coarse/boottime e espera absoluta realtime seguem aproximações. HVF ganha espera e operações básicas de arquivo com validação, rejeita mmap de fd write-only e flags fixas conflitantes. Testes portáveis e fixtures Native/HVF ampliados.
