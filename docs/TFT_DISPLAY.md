# Display TFT 2,4" SPI — ESP32CAM v1.1.0

## Visão Geral
A versão **v1.1.0 (TFT Edition)** adiciona suporte nativo ao display **TFT SPI de 2,4" (240×320)** utilizando o subsistema oficial **`esp_lcd`** do ESP-IDF com transferência **SPI2 + DMA** e decodificação JPEG otimizada via **`espressif/esp_jpeg`**.

## Controladores Suportados
- **ST7789** *(padrão)*: inicializado via `esp_lcd_new_panel_st7789`.
- **ILI9341** *(alternativo selecionável em tempo de execução)*: inicializado sobre o mesmo barramento `esp_lcd_panel_io_spi` via sequência nativa `SLPOUT/COLMOD/MADCTL/DISPON`.

> **Nota sobre MISO:** Como `SDO/MISO` não está conectado na montagem física, o firmware não realiza leitura de ID SPI do display. A inicialização valida o barramento SPI/DMA e a confirmação visual deve ser feita diretamente na tela física (usando os testes da aba **Display TFT**).

## 8 Modos de Exibição
1. **Câmera ao vivo (`live`)**: exibe o vídeo da OV5640 compartilhado pelo `FrameHub` (sem dupla captura).
2. **Última fotografia (`last_photo`)**: exibe a última foto capturada via `/capture` ou galeria (mantida em PSRAM).
3. **Informações do sistema (`system_info`)**: CPU, temperatura, RAM, PSRAM, DMA livre, câmera, TFT e uptime.
4. **Informações de Wi-Fi (`wifi_info`)**: SSID, IP, mDNS (`esp32cam.local`), MAC e RSSI.
5. **Relógio digital (`clock`)**: relógio grande sincronizado via NTP.
6. **Teste de cores (`color_bars`)**: 8 barras de cores SMPTE.
7. **Tela preta (`black`)**: limpa todos os pixels (o backlight permanece ligado pois `LED` está ligado diretamente em `3V3`).
8. **Identificação ESP32CAM (`identity`)**: logo, versão e endereço de acesso.

## 13 Testes de Diagnóstico (`POST /api/tft/test`)
Disponíveis na aba **Display TFT**: `red`, `green`, `blue`, `white`, `black`, `color_bars`, `gradient`, `text`, `shapes`, `orientation`, `camera_render`, `fps_benchmark` e `spi_benchmark`. Todos os resultados são registrados no monitor serial (115200 bps) e exibidos em JSON na interface web.
