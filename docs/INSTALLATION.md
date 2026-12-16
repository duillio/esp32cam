# Guia de Instalação — ESP32CAM

## 1. Instalação via WebFlash (Navegador — Mais Fácil)

**Requisitos:** Google Chrome ou Microsoft Edge (desktop) + cabo USB-C de dados.

1. Conecte a placa **ESP32-S3-WROOM N16R8** à porta USB do computador.
2. Acesse **[https://duillio.github.io/esp32cam/](https://duillio.github.io/esp32cam/)**.
3. Clique em **Conectar ESP32 e Instalar Firmware** e selecione a porta serial correspondente.
4. Aguarde a gravação concluir (100%).
5. Clique em **Logs & Console** (115200 bps) para visualizar a senha inicial gerada exclusivamente para a sua placa.

### Modo BOOT Manual (se necessário)
Se o navegador ou `esptool` não conseguir entrar em modo de gravação automaticamente:
1. Segure o botão **BOOT** na placa.
2. Pressione e solte o botão **RST** (EN).
3. Solte o botão **BOOT**.
4. Inicie a gravação novamente.

---

## 2. Instalação via `esptool` (Linha de Comando)

Baixe o arquivo `esp32cam-v1.0.0-merged.bin` na página de [Releases](https://github.com/duillio/esp32cam/releases) e valide o checksum SHA-256:

```bash
esptool.py --chip esp32s3 --port COMx --baud 460800 write_flash 0x0 esp32cam-v1.0.0-merged.bin
```

---

## 3. Compilação a partir do Código-Fonte (ESP-IDF)

```bash
git clone https://github.com/duillio/esp32cam.git
cd esp32cam
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

---

## 4. Configuração Inicial do Wi-Fi (`ESP32CAM-SETUP`)

No primeiro boot (ou após factory reset), a placa inicia automaticamente em modo Access Point seguro:

1. Abra o monitor serial em **115200 bps** e anote a senha inicial (`Initial Pass` / `AP Setup Pass`).
2. No celular ou computador, conecte-se à rede Wi-Fi **`ESP32CAM-SETUP`** utilizando essa senha.
3. Acesse **`http://192.168.4.1`** (ou aguarde o Captive Portal abrir automaticamente).
4. Faça login com usuário `admin` e a senha inicial.
5. Vá na aba **Rede**, clique em **Buscar Redes**, selecione sua rede Wi-Fi 2.4 GHz, informe a senha e clique em **Salvar e Conectar**.
6. Após a placa validar a conexão, ela desativará o Access Point `ESP32CAM-SETUP` automaticamente e ficará acessível em:
   - **`http://esp32cam.local`** (via mDNS)
   - **`http://<IP-ATRIBUÍDO>`**
7. **Importante:** acesse a aba **Administração** e altere a senha administrativa padrão.

---

## 5. Atualização OTA pelo Navegador

1. Baixe apenas o arquivo de aplicação `firmware.bin` da release desejada.
2. Na interface web da câmera, abra a aba **Administração → Atualização de Firmware (OTA A/B)**.
3. Selecione o `.bin` e clique em **Enviar Firmware OTA**.
4. Aguarde a barra de progresso atingir 100%; o LED ficará branco durante a gravação e a placa reiniciará automaticamente.
5. Caso a nova imagem falhe ao iniciar, o bootloader do ESP-IDF realiza **rollback automático** para a partição anterior.
