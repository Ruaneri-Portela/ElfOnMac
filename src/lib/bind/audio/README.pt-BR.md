# Ponte OpenAL

O linker nativo interno resolve uma lista explícita de funções AL/ALC tipadas. Dispositivos/contextos permanecem opacos. Argumentos e retornos de ponto flutuante são preservados; cada chamada usa a proteção de TLS host existente. A inicialização é thread-safe e a biblioteca fica carregada durante todo o processo.

Ordem: OpenAL Soft no bundle, Homebrew/MacPorts e OpenAL.framework. Defina EOM_OPENAL_BACKEND como auto (padrão), soft, apple ou off; EOM_OPENAL_LIBRARY absoluto substitui a descoberta, exceto no modo off. Um backend sem todas as exportações principais é rejeitado. O dlopen do convidado não escolhe caminhos host arbitrários.

Reprodução, streaming, fontes/listener/buffers, modelos de distância, captura e dispositivos/contextos são encaminhados. EFX, contexto por thread e SOFT loopback exigem grupos completos de símbolos exportados. Extensões desconhecidas e callbacks ficam ocultos. As strings AL/ALC usam buffers separados por thread, válidos até a próxima consulta do mesmo tipo. Extensões disponíveis apenas por consulta de endereço específica do backend não são implementadas.

Execute a regressão sem dispositivo: `ctest --test-dir build -R openal_bridge --output-on-failure`. Em Linux, use -DEOM_PORTABLE_TESTS_ONLY=ON. Hardware real, permissões de captura, ABI nativa do convidado, aplicações Linux e HVF exigem validação separada. Não substitui um loader Linux genérico.
