# Desempenho e Arquitetura TFT — ESP32CAM v1.1.0

## Arquitetura de Captura Única (`FrameHub`)
Para evitar que o streaming web e o display TFT disputem a câmera OV5640 ou façam duas capturas por frame:
1. Uma única tarefa FreeRTOS (`frame_hub`, Core 1) captura cada frame JPEG da OV5640 apenas quando há pelo menos um consumidor ativo (`WEB` ou `TFT`).
2. O frame JPEG validado (`0xFF 0xD8`) é publicado em um buffer compartilhado em PSRAM com número de sequência (`seq`).
3. O servidor MJPEG (porta `81`) e a tarefa de renderização TFT (`tft_render`, Core 0) consomem de forma independente, descartando automaticamente frames atrasados (`frames_dropped`).

## Pipeline de Decodificação JPEG → RGB565 → SPI DMA
- **Decodificação (`espressif/esp_jpeg` / Tjpgd):**
  - Em `QVGA (320×240)`: decodificação `1:1` direta para RGB565 big-endian (`swap_color_bytes = 1`), sem passo extra de inversão de bytes.
  - Em `VGA (640×480)`: decodificação acelerada `1:2` → `320×240` diretamente pelo Tjpgd!
  - Em resoluções maiores (`SVGA..UXGA`): fator `1:4` + redimensionamento proporcional (*fit*) ou preenchimento (*fill*).
- **Transferência SPI DMA:**
  - Framebuffer completo (`320×240×2 = 153,6 KB`) em PSRAM.
  - Transferência em faixas de 40 linhas (`320×40×2 = 25,6 KB`) via buffer interno `MALLOC_CAP_DMA`, preservando DRAM interna livre.
- **Teto teórico SPI (320×240 RGB565 = 1,23 Mbit/frame):**
  - `10 MHz` → ~8 FPS máx. SPI
  - `20 MHz` *(padrão)* → ~16 FPS máx. SPI
  - `40 MHz` *(jumpers curtos)* → ~32 FPS máx. SPI
- **FPS recomendado:** 10–15 FPS em QVGA @ 20 MHz (ou até 20 FPS @ 40 MHz) para operação simultânea WEB + TFT estável.
