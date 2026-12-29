# Aplicativos i386 no MOM

**Evidência histórica i386.** Os resultados abaixo não validam PPC nem Unicorn nativo nos dois hosts. Consulte [Motores](ENGINES.pt-BR.md) para a matriz atual.

[English](MOM_APPS.md) · [Compilação e referências](MOM.pt-BR.md)

São testes locais em Apple Silicon com MOM e FEX, sem campanhas completas.
Os jogos e aplicativos são fornecidos separadamente. Execute na raiz do repositório.

| Aplicativo | Observado | Verificação pendente |
| --- | --- | --- |
| Portal | `testchmb_a_00`: mapa, quadros variando, PCM não silencioso e movimento | Controle físico e campanha completa |
| Half-Life 2 | `d1_trainstation_02`: mapa, quadros variando, PCM não silencioso e movimento | Controle físico e campanha completa |
| Team Fortress 2 | Em Release, `ctf_2fort` offline chega a `Spawn Server` e `SV_ActivateServer`. Requer o launcher i386 `hl2_osx`. | Falha em `CNavArea::PostLoad` antes de `getpos`; sem mapa jogável confirmado |
| Halo 2.0.4 (MacSoft) | Tela cheia a 2560×1440, centralizada na área de 3024×1898, áudio não silencioso e entrada por controle virtual | Textura incompleta na inicialização; controle físico e campanha completa |
| Firefox 3.6.28 | Carrega XUL e localiza recursos do pacote | Janela do navegador não confirmada |
| VLC 1.1.12 | Carrega libvlc e 256 plugins, incluindo TagLib | Sem janela ou reprodução confirmadas |

## Como reproduzir

```sh
games="$HOME/Library/Application Support/Steam/steamapps/common"
python3 tests/mom_portal_smoke.py --audio --joystick
python3 tests/mom_portal_smoke.py --game "$games/Half-Life 2" --map d1_trainstation_02 --audio --joystick
SteamAppId=440 timeout -k 2 420 build/mom run --engine fex --cpu i386 -- "$games/Team Fortress 2" -noip -nomaster +sv_lan 1 -novid -insecure -windowed -condebug +developer 1 +joystick 1 +mat_picmip 2 +mat_reducefillrate 1 +r_rootlod 2 -no_texture_stream +map ctf_2fort +wait 900 +getpos +quit
MOM_FULLSCREEN=1 MOM_AGL_TRACE=1 MRC_LOG_LEVEL=debug timeout -k 2 90 build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/Halo 2.0.4.app"
MOZ_CRASHREPORTER_DISABLE=1 timeout -k 2 60 build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/Firefox.app" -no-remote about:blank
timeout -k 2 60 build/mom run --engine fex --cpu i386 -- "$HOME/Downloads/VLC.app" -vv
```

Troque `--joystick` por `--pad-motion` para testar movimento por controle virtual.
Esse modo exige duas leituras estáveis de `getpos`, eventos de movimento e retorno
do analógico esquerdo do mesmo controle SDL e uma nova posição sem `+forward`.
Por padrão, o teste compara duas leituras de `getpos` antes e depois de `+forward`;
`--joystick` habilita a entrada, mas não prova que o movimento veio do controle.
`--audio` pede um som de botão e exige PCM não silencioso. Encerramento pelo
limite de tempo não conta como saída normal.

No SDL ≥2.0.14, `MOM_TEST_PAD=300:8` conecta um controle virtual e mantém o
analógico esquerdo para cima e o direcional para baixo por oito quadros a partir
do quadro 300. Use `MOM_INPUT_TRACE=1 MRC_LOG_LEVEL=debug` para ver os eventos.
No Carbon, o analógico esquerdo corresponde a WASD, o direcional às setas e
A/B/X/Y a Return/Escape/E/Espaço. F11 alterna a tela cheia.
`MOM_GL_TRACE_TEX=1` verifica as dimensões das texturas durante a renderização.
