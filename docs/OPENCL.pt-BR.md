# Plano do binding OpenCL

[English](OPENCL.md) · **Português (BR)** · [Documentação](README.pt-BR.md)

**Estado: fatia experimental de soma vetorial.** Um shim para convidados
Linux, dispatch host e carregamento ELF foram implementados para um pequeno
subconjunto OpenCL 1.2. Um guest de soma vetorial passou nos Macs Apple Silicon
e Intel testados, e o `clinfo` enumera a plataforma e o dispositivo Apple pelo
shim. Isso não comprova compatibilidade geral com aplicações OpenCL.

## Evidência do runtime host

O probe nativo pode ser compilado e executado em cada host suportado:

```sh
clang -Wall -Wextra -Werror -Wno-deprecated-declarations \
  tests/opencl_host_probe.c -framework OpenCL -o /tmp/eom-opencl-host-probe
/tmp/eom-opencl-host-probe
```

No host Apple Silicon testado, o OpenCL 1.2 da Apple apresentou uma GPU
disponível (`Apple M4 Pro`). No host Intel testado, o OpenCL 1.2 da Apple
apresentou uma CPU disponível (`12th Gen Intel Core i7-12700H`) e uma GPU
(`AMD - GeForce RTX 3050 Laptop GPU`). Isso é evidência somente do host, para
essas versões do macOS e máquinas. A Apple depreciou OpenCL; disponibilidade e
dispositivos não são garantidos em outras versões do macOS ou hardware.

## Fatia implementada do binding convidado

Aplicações Linux esperam `libOpenCL.so.1`; o macOS fornece o framework OpenCL.
Um ELF convidado não pode carregar o framework diretamente. O binding mínimo
usa:

1. Um shim `libOpenCL.so.1` com ABI convidada e mapeamento desse SONAME no loader.
2. Uma ponte por syscall customizada (`0x6000`) para o dispatch host do
   framework OpenCL.
3. Uma fatia vertical deliberadamente pequena do OpenCL 1.2: descoberta de
   plataformas/dispositivos, criação de context (incluindo propriedades
   `CL_CONTEXT_PLATFORM`) e command queue, informações de context, alocação e
   transferências de buffers, compilação de programas-fonte, argumentos e
   work-group info de kernels, enqueue de NDRange, readback bloqueante e
   liberação dos objetos.

   O fixture de soma vetorial confere os resultados exatos e terminou com
   sucesso nas duas ISAs nativas testadas. Notificações por callback são
   descartadas porque o framework host não consegue executar código do
   convidado na própria thread; `clGetExtensionFunctionAddress` não reporta
   extensões.

Os intervalos convidados são verificados contra os mapeamentos atuais de
memória Mach e as permissões necessárias de leitura/escrita antes do acesso; a
verificação não prova que o mapeamento pertence ao convidado. Handles de
objetos OpenCL são traduzidos para tokens opacos do convidado, em vez de expor
ponteiros host; tokens desconhecidos ou do tipo errado são rejeitados. Ainda
não é uma fronteira de segurança: as verificações de mapeamento estão sujeitas
a corridas, o convidado executa no mesmo processo host e o driver OpenCL nativo
recebe kernels controlados pelo convidado. Não execute convidados não confiáveis
com esse binding ativo. Propriedades de context com valores ponteiro,
listas/callbacks de eventos, imagens, compartilhamento GL, extensões e
callbacks assíncronos no convidado continuam sem suporte.

## Testes de aceitação

O fixture de soma vetorial cobre descoberta, transferências de buffers,
compilação de fonte, execução do kernel, readback exato e liberação dos
objetos. Testes host também rejeitam ponteiros de saída não mapeados/somente
leitura, strings malformadas, endereços de request inválidos e handles de
objetos inválidos ou de tipo incorreto. Falhas de build do driver, esgotamento
da tabela de handles e hosts sem dispositivo OpenCL utilizável ainda precisam
de testes dedicados. O probe nativo continua sendo evidência somente do host.

Compile e execute o fixture convidado em um host com Zig e dispositivo OpenCL
utilizável:

```sh
ZIG=/path/to/zig sh tests/build_opencl_vector_add.sh arm64 build/opencl-arm64
ELFONMAC_LIB_PATH="$PWD/build/opencl-arm64/lib" \
  timeout -k 1 30 ./build/ElfOnMac build/opencl-arm64/opencl-vector-add.elf
```

Use `x86_64` em um Mac Intel. O resultado `OpenCL vector-add PASS` foi obtido
nos dois hosts testados.

Com os shims compilados por `cmake --build build --target modules` e o
`clinfo` instalado no rootfs convidado, a enumeração de dispositivos pode ser
conferida direto:

```sh
timeout -k 1 30 ./build/ElfOnMac --root assets/eom-alpine --gpu /usr/bin/clinfo
```

OpenCL continua depreciado pela Apple, e a disponibilidade de
runtime/dispositivos não é garantida em outras versões do macOS ou hardware.
