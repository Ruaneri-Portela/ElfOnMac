# Documentação

[English](README.md) · **Português (BR)** · [Projeto](../README.pt-BR.md)

Leia [Uso](USAGE.pt-BR.md) primeiro para compilar e executar um convidado. A matriz de [Compatibilidade](COMPATIBILITY.pt-BR.md) é a referência canônica de suporte; implementação não equivale a validação nativa.

| Tópico | Referência |
| --- | --- |
| Matriz de CPU, motores, compilação e pipelines | [Motores](ENGINES.pt-BR.md) |
| Maturidade dos componentes, prioridades e escopo da revisão | [Revisão dos componentes](COMPONENT_REVIEW.pt-BR.md) |
| Instalação, opções, ambiente e limites | [Uso](USAGE.pt-BR.md) |
| Servidores de display (XQuartz stock/custom, eomxserver, Wayland) | [Servidores de display](DISPLAY_SERVERS.pt-BR.md) |
| Encaminhamento de display e áudio (X11, PulseAudio) | [X11 e PulseAudio](X11_PULSEAUDIO.pt-BR.md) |
| Apresentação X11 (MIT-SHM, cache, medições) | [Apresentação X11](X11_PRESENTATION.pt-BR.md) |
| Loader, JIT, adaptadores ABI e subsistemas | [Arquitetura](ARCHITECTURE.pt-BR.md) |
| Diagrama da arquitetura do runtime | [Diagrama (SVG)](arquitetura.svg) |
| Carregamento ELF, stack inicial e ABI de syscall | [Inicialização](PROCESS_STARTUP.pt-BR.md) |
| Famílias de syscall e subconjuntos documentados | [Cobertura de syscalls](SYSCALL_COVERAGE.pt-BR.md) |
| Suporte, resultados históricos e roteiro | [Compatibilidade](COMPATIBILITY.pt-BR.md) |
| Paridade de recursos do elfuse e lacunas de implementação | [Paridade elfuse](ELFUSE_PARITY.pt-BR.md) |
| Revisão de paridade com o elftrans e matriz de lacunas | [Paridade elftrans](ELFTRANS_PARITY.md) |
| Estado e limites da vinculação OpenCL | [OpenCL](OPENCL.pt-BR.md) |
| Notas e acompanhamentos da auditoria do runtime | [Auditoria do runtime](RUNTIME_AUDIT.pt-BR.md) |
| Núcleo compartilhado do runtime (MRC) | [MacRuntimeCore](MRC.pt-BR.md) |
| Personalidade Darwin e loader Mach-O (MOM) | [MachOnMac](MOM.pt-BR.md) |
| Jogos e aplicativos i386: resultados e comandos | [Aplicativos no MOM](MOM_APPS.pt-BR.md) |
| Arquitetura dos três projetos e tracker de fases | [Ecossistema do runtime](ECOSYSTEM.pt-BR.md) |
| Trabalho em aberto e pendências | [TODO](TODO.pt-BR.md) |
| Testes portáveis e integração macOS | [Testes](TESTING.pt-BR.md) |
| Linker dinâmico e ponte libc | [Internals ELF](../src/lib/eom/core/elf/README.pt-BR.md) |
| Layout do código e donos de subsistema | [Arquitetura do código](../src/README.pt-BR.md) |
| Regras de contribuição | [Contribuição](../CONTRIBUTING.pt-BR.md) |

O inglês é o idioma canônico da documentação. Atualize a página `.pt-BR.md` correspondente na mesma mudança. Os caminhos antigos de arquitetura, startup e README ARM64 permanecem como redirecionamentos. O [diagrama do runtime](arquitetura.svg) mostra os limites atuais entre EOM, MRC e MOM; é uma visão geral, não uma especificação da implementação.
