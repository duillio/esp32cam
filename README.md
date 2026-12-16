# ESP32CAM — Firmware de Câmera IP Inteligente para ESP32-S3 N16R8 + OV5640

[![Build & Test](https://github.com/duillio/esp32cam/actions/workflows/build.yml/badge.svg)](https://github.com/duillio/esp32cam/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/duillio/esp32cam)](https://github.com/duillio/esp32cam/releases)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

**ESP32CAM** é uma firmware completa, otimizada e segura desenvolvida em **ESP-IDF (C/C++)** para transformar a placa **ESP32-S3-WROOM N16R8** (16 MB Flash QIO + 8 MB Octal PSRAM) com sensor **OV5640 de 5 megapixels** em uma câmera IP inteligente com interface web embarcada 100% offline.

- **Instalador WebFlash (GitHub Pages):** https://duillio.github.io/esp32cam/
- **Repositório:** https://github.com/duillio/esp32cam
- **Versão atual:** `v1.1.0` — **TFT Display Integration** (variantes **TFT Edition** e **Standard**)

---

## Principais Recursos

- **Sensor OV5640 (5 MP) com detecção automática:** validação de PID (`0x5640`), frame buffers em PSRAM, captura nativa JPEG, XCLK em 20 MHz (ajustável para diagnóstico) e recuperação automática de falhas.
- **Streaming MJPEG Assíncrono (`GET /stream`):** tarefa FreeRTOS dedicada via `httpd_req_async_handler_begin` — o streaming não bloqueia APIs REST nem capturas de fotografia.
- **Resoluções separadas (Streaming vs. Fotografia):** streaming estável de QVGA (320×240) até UXGA (1600×1200) e fotografias até **QSXGA / 5 MP (2592×1944)**, além de 3 perfis rápidos (**Performance**, **Balanceado**, **Alta Qualidade**).
- **Interface Web Embarcada (Dark Mode, ~17 KB gzip):** zero CDNs ou dependências externas, 6 abas completas:
  1. **Live Camera:** vídeo ao vivo, indicador LIVE, FPS, latência, captura de foto, tela cheia, zoom digital, espelhamento/inversão, qualidade JPEG e perfis.
  2. **Galeria:** microSD (SDMMC 1-bit) com miniaturas, visualização em lightbox, download, exclusão segura e fallback de download direto pelo navegador sem cartão.
  3. **Configurações da Câmera:** todos os controles suportados pela OV5640 com persistência inteligente em NVS.
  4. **Monitoramento do Sistema:** dashboard em tempo real com CPU, temperatura interna, RAM, PSRAM, Flash, microSD, Wi-Fi e gráficos leves em Canvas.
  5. **Configuração de Rede:** scan Wi-Fi, DHCP/IP estático, mDNS (`http://esp32cam.local`), NTP e fuso horário.
  6. **Administração:** troca de senha, LED RGB WS2812, OTA A/B, exportação/importação de config sem credenciais, logs em tempo real, reboot e factory reset.
- **Configuração inicial Wi-Fi (Captive Portal):** Access Point `ESP32CAM-SETUP` (`http://192.168.4.1`) com senha individual por dispositivo exibida no monitor serial.
- **Segurança:** senha administrativa com hash SHA-256 iterado + salt em NVS, sessões `HttpOnly; SameSite=Strict`, HTTP Basic Auth para APIs/IA, proteção CSRF, rate limiting e proteção contra path traversal.
- **Atualização OTA A/B com Rollback Automático:** tabela de partições de 16 MB com duas partições de app de 4 MB (`ota_0` e `ota_1`).
- **Pronta para IA e Automação:** endpoint `GET /capture` e API REST JSON compatíveis com OpenAI, Google Gemini, NVIDIA NIM, Llama, Nemotron, Home Assistant e Projeto Mark I.

---

## Instalação Rápida

### Opção 1 — WebFlash pelo Navegador (Recomendado)
1. Conecte o **ESP32-S3-WROOM N16R8** ao computador via USB-C.
2. Abra **[https://duillio.github.io/esp32cam/](https://duillio.github.io/esp32cam/)** no Google Chrome ou Microsoft Edge.
3. Clique em **Conectar ESP32 e Instalar Firmware**.
4. Após a gravação, clique em **Logs & Console** (115200 bps) para anotar a senha inicial única do dispositivo.

### Opção 2 — Compilação Local com ESP-IDF
```bash
git clone https://github.com/duillio/esp32cam.git
cd esp32cam
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

Consulte [docs/INSTALLATION.md](docs/INSTALLATION.md) para detalhes completos, modo BOOT e `esptool`.

---

## Documentação

| Documento | Conteúdo |
|---|---|
| [docs/HARDWARE.md](docs/HARDWARE.md) | Pinout completo, GPIOs reservados (PSRAM/USB), microSD 1-bit e LED WS2812 |
| [docs/INSTALLATION.md](docs/INSTALLATION.md) | WebFlash, `esptool`, ESP-IDF, configuração inicial `ESP32CAM-SETUP` e OTA |
| [docs/API.md](docs/API.md) | Referência completa dos 22 endpoints REST, autenticação, `curl`, Python e integração com IA |
| [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md) | Solução de problemas de câmera, PSRAM, Wi-Fi, microSD, OTA e Web Serial |
| [docs/TFT_DISPLAY.md](docs/TFT_DISPLAY.md) | Arquitetura do Display TFT 2,4" SPI (ST7789/ILI9341), 8 modos e 13 testes |
| [docs/TFT_PINOUT.md](docs/TFT_PINOUT.md) | Pinagem obrigatória em 2 protoboards e tratamento do conflito GPIO 40 |
| [docs/TFT_PERFORMANCE.md](docs/TFT_PERFORMANCE.md) | FrameHub (captura única), JPEG Tjpgd, SPI DMA e metas de FPS |
| [CHANGELOG.md](CHANGELOG.md) | Histórico de versões |

---

## Dependências Fixadas

| Componente | Versão | Licença |
|---|---|---|
| ESP-IDF | `v6.0.3` (compatível `>=5.2.0`) | Apache-2.0 |
| `espressif/esp32-camera` | `2.2.0` | Apache-2.0 |
| `espressif/mdns` | `1.16.0` | Apache-2.0 |
| `espressif/led_strip` | `3.1.1` | Apache-2.0 |
| `espressif/cjson` | `1.7.19~2` | MIT |

## Licença

Este projeto está licenciado sob a **Licença MIT** — veja [LICENSE](LICENSE). As dependências da Espressif seguem suas respectivas licenças open-source (Apache-2.0 / MIT).
