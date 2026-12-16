# Changelog

Todas as mudanças notáveis do projeto **ESP32CAM** serão documentadas neste arquivo.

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
