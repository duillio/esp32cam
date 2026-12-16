# Troubleshooting — ESP32CAM

## 1. Câmera não detectada (`esp_camera_init failed`)
- Verifique se o cabo flat (FPC) da **OV5640** está bem encaixado e travado no conector da placa.
- Confirme que a placa utilizada é **ESP32-S3-WROOM N16R8** com o pinout de `main/board_config.h` (NÃO compatível com AI-Thinker ESP32-CAM).
- Teste reduzir o clock `XCLK` para `16` ou `12 MHz` na aba **Câmera** caso haja interferência de sinal no FPC.
- Verifique a alimentação USB: a OV5640 + Wi-Fi pode exigir picos de até 500–700 mA. Use cabo USB-C curto e de boa qualidade.

## 2. PSRAM não reconhecida
- Confirme em `sdkconfig.defaults` que `CONFIG_SPIRAM_MODE_OCT=y` está ativo (placas N16R8 usam PSRAM **Octal SPI**, não Quad SPI).
- Nunca conecte periféricos nos GPIOs **35, 36 ou 37**.

## 3. Não consigo acessar `http://esp32cam.local`
- Alguns dispositivos Android mais antigos ou redes corporativas bloqueiam mDNS (`.local`).
- Verifique o endereço IP diretamente no monitor serial (115200 bps) ou na tabela DHCP do roteador e acesse `http://<IP>`.

## 4. Esqueci a senha administrativa ou errei a senha do Wi-Fi
- Se a placa não conseguir conectar ao Wi-Fi após 8 tentativas, ela reativa automaticamente o Access Point **`ESP32CAM-SETUP`** (`http://192.168.4.1`).
- Caso tenha esquecido a senha administrativa, apague a partição NVS via `esptool` ou regrave marcando **Erase device** no WebFlash:
  ```bash
  esptool.py --chip esp32s3 --port COMx erase_region 0x9000 0x6000
  ```
  No próximo boot, a senha inicial única do dispositivo será gerada novamente e exibida no monitor serial.

## 5. microSD não montado
- Formate o cartão em **FAT32** (cartões exFAT de 64 GB+ precisam ser formatados em FAT32).
- Sem microSD, a câmera continua operando normalmente e o botão **Capturar Foto** baixa a imagem diretamente pelo navegador.

## 6. Streaming lento ou travando em resoluções altas
- Resoluções acima de **UXGA (1600×1200)** — como Full HD, QXGA e QSXGA (5 MP) — são reservadas para **captura de fotografias** para evitar saturação de banda Wi-Fi e DMA.
- Para máxima fluidez no vídeo ao vivo, utilize o perfil **Performance (VGA)** ou **Balanceado (SVGA)**.
