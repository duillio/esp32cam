# Changelog

Todas as mudanças notáveis do projeto **ESP32CAM** serão documentadas neste arquivo.

## [v1.1.2] — 2026-12-16

### Corrigido
- **Corrigida condição de corrida no buffer DMA do TFT (`trans_queue_depth = 1`):** evita sobrescrita de `s_dma_strip` enquanto a faixa anterior ainda está em transmissão SPI DMA, eliminando flicker/piscadas.
- **Frequência SPI inicial segura em `10 MHz`** para montagens com jumpers em duas protoboards (`20 MHz` e `40 MHz` continuam selecionáveis na aba Display TFT).
- **Diagnóstico GPIO (`GPIO 38` e `GPIO 39`):** reconhecidos corretamente os resistores pull-up externos de 10 kΩ do slot microSD integrado na placa (eliminando falso alerta de curto em 3,3V).

## [v1.1.1] — 2026-12-16

### Corrigido
- **Controlador padrão ILI9341 com sequência completa de inicialização** (power control `0xC0..0xC7`, VCOM, frame rate `0xB1`, display function `0xB6`, curvas gama `0xE0/0xE1` e `BGR=true`) + sincronização `CASET/RASET/RAMWR (0x2C)` por faixa DMA, eliminando tela piscando no display TFT 2,4" (ST7789 continua selecionável na interface web).

## [v1.1.0] — 2026-12-16 — TFT Display Integration

### Adicionado
- **Suporte ao Display TFT SPI 2,4" (240×320):** driver oficial `esp_lcd` + SPI2 DMA com suporte a **ST7789** (padrão) e **ILI9341** (alternativo) na pinagem obrigatória (`CS=47, RST=40, DC=21, MOSI=41, SCLK=42`, sem MISO/touchscreen, LED em 3V3).
- **Dois perfis de hardware com proteção `static_assert` para o conflito do GPIO 40:**
  - `ESP32CAM TFT Edition` (padrão): TFT habilitado, microSD desabilitado.
  - `ESP32CAM Standard`: microSD habilitado, TFT desabilitado.
- **Gerenciador central de frames (`FrameHub`):** captura única da OV5640 compartilhada simultaneamente entre o streaming MJPEG Web e o Display TFT, com descarte de frames atrasados e armazenamento da última foto em PSRAM.
- **Nova aba `Display TFT` na interface web** (Dark Mode offline) + botão destacado **Exibir no TFT** na aba **Live Camera** com métricas simultâneas WEB + TFT.
- **8 modos de exibição no TFT:** Câmera ao vivo, Última foto, Info do Sistema, Info Wi-Fi, Relógio digital, Barras de cores, Tela preta e Identificação ESP32CAM + **Tela de Boot** completa.
- **13 testes de diagnóstico do display** (`POST /api/tft/test`) e **11 novos endpoints REST** (`/api/tft/*`).
- **WebFlash atualizado** com seleção de variante (`TFT Edition` vs `Standard`), manifestos dedicados e preservação do histórico de versões.

### Corrigido
- Removida chamada automática de `esp_camera_af_init()` no boot para evitar tela preta em módulos OV5640 de foco fixo (autofoco mantido sob demanda no botão **Focar (AF)**).

## [v1.0.5] — 2026-12-16

### Adicionado & Corrigido
- **Diagnóstico completo de TODOS os 49 GPIOs (`GPIO 0..48`) via `GET /api/gpio/diagnostics`:** testa ativamente todos os pinos livres (curto GND/3.3V via pull-up/pull-down + varredura ativa open-drain de curto entre pares de pinos livres), barramento DVP da câmera (`D0..D7`), microSD, LED WS2812 e identifica com segurança os pinos reservados (Flash/Octal PSRAM, USB, UART), com filtros por categoria na interface web.
- **Correção crítica de qualidade OV5640:** removido `set_gainceiling` (que escrevia enum `2` diretamente nos registradores `0x3A18/0x3A19` da OV5640 em unidades de 1/16x) e preservada a calibração ISP/auto-sharpness de fábrica quando os ajustes estão no padrão (`0`).

## [v1.0.4] — 2026-12-16

### Melhorado
- **Qualidade de imagem OV5640:** corrigida sobrescrita de registradores de exposição/ganho manual quando AEC/AGC estão ativos (eliminando estourado e tom magenta), ativados `raw_gma`, `dcw`, `denoise=4` e limite `GAINCEILING_8X`.
- **Autofoco (VCM) nativo da OV5640:** inicialização automática de autofoco no boot + botão **Focar (AF)** na barra de vídeo (`POST /api/camera/autofocus`).
- Descarte de 3 frames de aquecimento ao trocar resolução em `/capture` para estabilização de exposição/AWB.

## [v1.0.3] — 2026-12-16

### Adicionado
- **Diagnóstico visual de GPIOs e detecção automática de curtos (`GET /api/camera/diagnostics`):** analisa os 8 pinos de dados DVP (`D0/GPIO11`..`D7/GPIO16`), detecta pares em curto (ex.: `GPIO 17 ↔ GPIO 16`), pinos travados em `0V`/`3.3V` e validação do cabeçalho JPEG, exibindo cards visuais na aba **Monitoramento** e banner de alerta automático no topo da interface.

## [v1.0.2] — 2026-12-16

### Alterado
- Modo aberto em rede local (sem senha): Access Point `ESP32CAM-SETUP` sem senha (`WIFI_AUTH_OPEN`) e acesso direto à interface web, streaming e API REST sem tela de login.

## [v1.0.1] — 2026-12-16

### Corrigido
- **Streaming MJPEG em servidor HTTP dedicado (porta 81, Core 1):** elimina conflitos com o servidor REST/UI da porta 80 (`httpd_sock_err: 104 / 11`), redirecionando `GET /stream` na porta 80 (`307`) e conectando a interface web diretamente à porta 81.
- **Desativado Wi-Fi Modem Sleep (`WIFI_PS_NONE`):** elimina travamentos de latência e quedas de FPS durante o streaming contínuo.
- **Validação de cabeçalho JPEG (SOI `0xFF 0xD8`)** antes de enviar cada frame MJPEG, evitando desconexões no decodificador do navegador.
- Exibição da senha inicial no monitor serial enquanto a senha padrão ainda não foi alterada.

## [v1.0.0] — 2026-12-16

### Adicionado
- Firmware completa em ESP-IDF para **ESP32-S3-WROOM N16R8** (16 MB QIO Flash + 8 MB Octal PSRAM) com sensor **OV5640 (5 MP)**.
- Mapeamento centralizado e validado em tempo de compilação em `main/board_config.h`, protegendo GPIOs reservados da PSRAM (35, 36, 37) e USB (19, 20).
- Detecção automática do sensor OV5640 (validação de PID `0x5640`), captura nativa em JPEG com frame buffers em PSRAM, XCLK em 20 MHz ajustável para diagnóstico e recuperação controlada de falhas.
- Streaming MJPEG assíncrono e não-bloqueante via `GET /stream` com controle de clientes simultâneos, medição de FPS e liberação garantida de frame buffers.
- Separação entre resoluções de streaming (QVGA a UXGA) e resoluções de fotografia (até QSXGA / 5 MP `2592x1944`), além de 3 perfis de qualidade (`performance`, `balanced`, `high_quality`).
- Interface web embarcada (gzip), 100% offline, responsiva e Dark Mode padrão com 6 abas: Live Camera, Galeria, Configurações da Câmera, Monitoramento do Sistema (com gráficos em Canvas), Configuração de Rede e Administração.
- Armazenamento de fotografias em cartão microSD (SDMMC 1-bit) com fallback de download direto pelo navegador quando sem cartão.
- Portal inicial Wi-Fi `ESP32CAM-SETUP` (`http://192.168.4.1`) com Captive Portal DNS, senha individual por dispositivo exibida no monitor serial, reconexão automática, mDNS (`http://esp32cam.local`) e NTP.
- Segurança: autenticação por sessão (Cookie `HttpOnly; SameSite=Strict`) + HTTP Basic Auth para APIs/IA, proteção CSRF, rate limiting, proteção contra path traversal na galeria e exportação de configuração sem credenciais.
- Atualização de firmware OTA A/B com partições de 4 MB, validação de cabeçalho ESP-IDF e rollback automático.
- LED RGB WS2812 integrado (GPIO 48) com indicação visual de status e controle manual/desativação pela interface web.
- API REST completa (22 endpoints) pronta para integração com OpenAI, Google Gemini, NVIDIA NIM, Llama, Nemotron, Home Assistant e Projeto Mark I.
- Instalador público **WebFlash** (ESP Web Tools) para GitHub Pages com offsets extraídos automaticamente de `flasher_args.json`.
- Pipelines GitHub Actions para build, testes automatizados, geração de artefatos/SHA-256, release versionada e deploy no GitHub Pages.
