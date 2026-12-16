# Pinout e Montagem do Display TFT 2,4" SPI — ESP32CAM v1.1.0

## Pinagem Obrigatória (Sem Touchscreen)

| Pino TFT | ESP32-S3-WROOM N16R8 | Função | Observação |
|---|---:|---|---|
| `VCC` | `3V3` | Alimentação | 3,3 V regulado |
| `GND` | `GND` | Terra comum | Conectar GND entre as 2 protoboards |
| `CS` | `GPIO 47` | Chip Select | SPI2 |
| `RESET` | `GPIO 40` | Reset do LCD | **Compartilhado com SD_DATA0 (microSD desabilitado)** |
| `DC` | `GPIO 21` | Data / Command | SPI2 |
| `SDI / MOSI` | `GPIO 41` | Dados SPI | SPI2 DMA |
| `SCK` | `GPIO 42` | Clock SPI | SPI2 DMA (10 / 20 / 40 MHz) |
| `LED` | `3V3` | Backlight | Fixo em 3,3 V (sem PWM) |
| `SDO / MISO` | Não conectado | — | Escrita unidirecional |
| `T_CLK..T_IRQ` | Não conectados | Touchscreen | **Não utilizado** |

## Diagrama de Conexão em Duas Protoboards (ESP32-S3 na Horizontal)

```text
  Protoboard 1 (Superior — ESP32-S3-WROOM N16R8 na horizontal, câmera OV5640 no FPC)
  +------------------------------------------------------------------+
  |  [USB-C]  ESP32-S3-WROOM N16R8   (GPIOs 35,36,37 = Octal PSRAM)  |
  |           3V3   GND   GPIO21  GPIO47  GPIO40  GPIO41  GPIO42     |
  +------------|-----|------|-------|-------|-------|-------|--------+
               |     |      |       |       |       |       |
               |     |      |       |       |       |       |  (Jumpers curtos)
               v     v      v       v       v       v       v
  +------------|-----|------|-------|-------|-------|-------|--------+
  |          VCC+LED GND    DC      CS     RESET   MOSI    SCK       |
  |                Display TFT 2,4" SPI (240 x 320)                  |
  |           (SDO/MISO e pinos T_CLK..T_IRQ desconectados)          |
  +------------------------------------------------------------------+
  Protoboard 2 (Inferior — Display TFT 2,4")
```

## Conflito Físico no GPIO 40 e Perfis de Hardware
- **`ESP32CAM TFT Edition` (`FEATURE_TFT_ENABLED=1`, `FEATURE_SDMMC_ENABLED=0`):** o `GPIO 40` é dedicado ao `TFT_RST` e o driver SDMMC **nunca** é inicializado.
- **`ESP32CAM Standard` (`FEATURE_TFT_ENABLED=0`, `FEATURE_SDMMC_ENABLED=1`):** o `GPIO 40` é dedicado ao `SD_DATA0` do microSD e o TFT **nunca** é inicializado.
- Validações `static_assert` em `main/board_config.h` impedem compilação com ambos habilitados ou com conflito nos GPIOs da câmera (`4..18`), PSRAM (`35..37`), USB (`19..20`) ou LED (`48`).
