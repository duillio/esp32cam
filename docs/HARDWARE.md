# Hardware — ESP32-S3-WROOM N16R8 + OV5640

## Especificações da Placa

| Parâmetro | Especificação |
|---|---|
| Módulo | ESP32-S3-WROOM N16R8 |
| CPU | Xtensa LX7 Dual-Core @ 240 MHz |
| Flash | 16 MB QIO @ 80 MHz |
| PSRAM | 8 MB Octal SPI (OPI) @ 80 MHz |
| Wi-Fi | 2.4 GHz IEEE 802.11 b/g/n |
| Bluetooth | Bluetooth 5 (LE) |
| Câmera | OV5640 (5 MP, até 2592 × 1944, DVP 8 bits) |
| Armazenamento | Slot microSD integrado (SDMMC 1-bit) |
| LED de Status | WS2812 RGB integrado no GPIO 48 |
| USB | Duas portas USB-C (USB Nativo OTG + USB-UART) |

---

## Mapeamento Completo de GPIOs (`main/board_config.h`)

> **Atenção:** NÃO utilize o mapeamento da placa ESP32-CAM AI-Thinker convencional. Todas as definições estão centralizadas em `main/board_config.h` com verificações `static_assert` em tempo de compilação.

| Função | GPIO | Observação |
|---|---:|---|
| `CAM_SIOD / SDA` | 4 | SCCB / I2C Data |
| `CAM_SIOC / SCL` | 5 | SCCB / I2C Clock |
| `CAM_VSYNC` | 6 | Vertical Sync |
| `CAM_HREF` | 7 | Horizontal Reference |
| `CAM_XCLK` | 15 | Clock externo (20 MHz padrão) |
| `CAM_PCLK` | 13 | Pixel Clock |
| `CAM_Y2 / D0` | 11 | Dado DVP bit 0 |
| `CAM_Y3 / D1` | 9 | Dado DVP bit 1 |
| `CAM_Y4 / D2` | 8 | Dado DVP bit 2 |
| `CAM_Y5 / D3` | 10 | Dado DVP bit 3 |
| `CAM_Y6 / D4` | 12 | Dado DVP bit 4 |
| `CAM_Y7 / D5` | 18 | Dado DVP bit 5 |
| `CAM_Y8 / D6` | 17 | Dado DVP bit 6 |
| `CAM_Y9 / D7` | 16 | Dado DVP bit 7 |
| `CAM_PWDN` | -1 | Não conectado no diagrama |
| `CAM_RESET` | -1 | Não conectado no diagrama |
| `SD_CMD` | 38 | microSD SDMMC 1-bit |
| `SD_CLK` | 39 | microSD SDMMC 1-bit |
| `SD_DATA0` | 40 | microSD SDMMC 1-bit |
| `LED RGB WS2812` | 48 | Indicador de status (não é flash) |
| `USB D-` | 19 | **Reservado** (USB nativo) |
| `USB D+` | 20 | **Reservado** (USB nativo) |
| `PSRAM OPI` | 35, 36, 37 | **Reservados** para Octal PSRAM (NÃO USAR) |

---

## LED RGB WS2812 — Códigos de Status (GPIO 48)

| Cor / Padrão | Significado |
|---|---|
| Azul piscando | Modo de configuração Wi-Fi (`ESP32CAM-SETUP`) ou conectando |
| Amarelo piscando | Inicialização da câmera OV5640 |
| Verde fixo | Conectado à rede e operacional |
| Roxo fixo | Transmissão MJPEG ativa |
| Vermelho piscando rápido | Erro (ex.: câmera não detectada ou falha OTA) |
| Branco fixo | Atualização de firmware OTA em andamento |

O LED pode ser controlado manualmente ou desativado pela aba **Administração** (persistido na NVS).

---

## Tabela de Partições (16 MB Flash)

Definida em `partitions.csv`:

| Partição | Tipo | Subtipo | Offset | Tamanho | Uso |
|---|---|---|---:|---:|---|
| `nvs` | data | nvs | `0x9000` | 24 KB | Configurações Wi-Fi, câmera, segurança e LED |
| `otadata` | data | ota | `0xF000` | 8 KB | Controle de boot OTA A/B |
| `phy_init` | data | phy | `0x11000` | 4 KB | Dados de calibração RF |
| `ota_0` | app | ota_0 | `0x20000` | 4 MB | Slot principal de aplicação |
| `ota_1` | app | ota_1 | `0x420000` | 4 MB | Slot secundário de aplicação (OTA + rollback) |
| `coredump` | data | coredump | `0x820000` | 64 KB | Diagnóstico de crash |
| `storage` | data | spiffs | `0x830000` | ~7.8 MB | Armazenamento reservado (LittleFS/futuro) |
