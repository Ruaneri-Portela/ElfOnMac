# Vulkan experimental no modo nativo

[Documentação técnica em inglês](VULKAN.md).

A ponte oferece enumeração de GPU, criação e destruição de instância e
dispositivo lógico, consultas de propriedades, filas e espera ociosa.
O driver do macOS é carregado dinamicamente e os identificadores do host
não são enviados diretamente ao convidado. O shim ELF deve ser compilado
para a arquitetura correta com `cmake --build build --target modules-gpu`.

O suporte ainda é parcial: não há comandos de renderização, compute,
swapchains, superfícies X11/Metal ou suporte HVF. A versão Vulkan do driver
não representa a cobertura de comandos da ponte. Consulte o guia em inglês
para instalação, variáveis de ambiente e próximos marcos.
