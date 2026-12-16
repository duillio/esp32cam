# Referência da API REST — ESP32CAM

Todas as rotas administrativas e de mídia são protegidas por autenticação.

## Autenticação & Segurança

- **Interface Web (Navegador):** `POST /api/auth/login` define o cookie `esp32cam_session` (`HttpOnly; SameSite=Strict`) e retorna `csrf_token`. Requisições de escrita (`POST`, `PATCH`, `DELETE`) devem enviar o cabeçalho `X-CSRF-Token`.
- **Clientes API / Scripts / IA / Home Assistant:** Utilize **HTTP Basic Auth** com usuário `admin` e a senha administrativa (`-u admin:SUA_SENHA`). Requisições com Basic Auth não exigem cabeçalho CSRF.
- **Limitação HTTP vs HTTPS:** Por padrão a firmware opera em HTTP na **rede local (LAN)** para maximizar desempenho de streaming MJPEG e compatibilidade com mDNS (`esp32cam.local`). **Não exponha a câmera diretamente à internet.** Caso precise de acesso remoto, utilize VPN (WireGuard/Tailscale) ou proxy reverso com TLS/HTTPS (Nginx/Caddy/Traefik).

---

## Tabela de Endpoints

| Método | Endpoint | Auth | Finalidade |
|---|---|:-:|---|
| `GET` | `/` | Não | Interface web SPA (gzip) |
| `GET` | `/stream` | Sim | Streaming MJPEG contínuo (assíncrono) |
| `GET` | `/capture` | Sim | Captura fotografia JPEG (`?res=QSXGA&download=1`) |
| `POST` | `/api/auth/login` | Não | Autenticação por sessão (retorna `csrf_token`) |
| `POST` | `/api/auth/logout` | Sim | Encerra sessão atual |
| `POST` | `/api/auth/password` | Sim | Altera senha administrativa |
| `GET` | `/api/status` | Parcial | Status resumido (detalhes completos quando autenticado) |
| `GET` | `/api/system` | Sim | Telemetria completa (CPU, RAM, PSRAM, temp, Wi-Fi, câmera, SD) |
| `GET` | `/api/camera` | Sim | Configurações atuais do sensor OV5640 |
| `PATCH` | `/api/camera` | Sim | Altera configurações, aplica `preset` ou `restore_defaults` |
| `GET` | `/api/camera/capabilities` | Sim | Resoluções suportadas (stream/foto) e controles ativos |
| `GET` | `/api/wifi/scan` | Sim | Lista redes Wi-Fi 2.4 GHz disponíveis |
| `POST` | `/api/wifi/config` | Sim | Configura Wi-Fi, IP estático, hostname, NTP e timezone |
| `GET` | `/api/gallery` | Sim | Lista fotografias salvas no microSD e uso do cartão |
| `POST` | `/api/gallery/capture` | Sim | Captura e salva fotografia no microSD |
| `GET` | `/api/gallery/download` | Sim | Baixa fotografia (`?file=IMG_...jpg&download=1`) |
| `DELETE` | `/api/gallery` | Sim | Exclui fotografia (`?file=IMG_...jpg`) |
| `GET` | `/api/logs` | Sim | Consulta logs (`?level=INFO&limit=120`) |
| `POST` | `/api/reboot` | Sim | Reinicia o dispositivo |
| `POST` | `/api/reset` | Sim | Restaura padrões de fábrica e reinicia |
| `POST` | `/api/ota` | Sim | Upload binário `.bin` para atualização OTA A/B |
| `POST` | `/api/led` | Sim | Controla LED RGB WS2812 (`enabled`, `mode`, `r`, `g`, `b`, `brightness`) |
| `GET` | `/api/config/export` | Sim | Exporta JSON de configuração **sem credenciais** |
| `POST` | `/api/config/import` | Sim | Importa JSON de configuração |
| `GET` | `/api/gpio/diagnostics` | Não | Diagnóstico completo de todos os 49 GPIOs (`0..48`) |
| `GET` | `/api/tft/status` | Não | Status atual do Display TFT |
| `POST` | `/api/tft/enable` | Não | Habilita renderização no TFT |
| `POST` | `/api/tft/disable` | Não | Desabilita renderização no TFT |
| `POST` | `/api/tft/stream/start` | Não | Inicia câmera ao vivo no TFT (via `FrameHub`) |
| `POST` | `/api/tft/stream/stop` | Não | Para câmera ao vivo no TFT |
| `GET` | `/api/tft/config` | Não | Consulta configurações do TFT |
| `POST` | `/api/tft/config` | Não | Altera controlador, rotação, FPS, SPI, espelhamento, cores |
| `POST` | `/api/tft/mode` | Não | Altera modo de exibição (`live`, `last_photo`, `system_info`, `wifi_info`, `clock`, `color_bars`, `black`, `identity`) |
| `POST` | `/api/tft/test` | Não | Executa um dos 13 testes de diagnóstico no TFT |
| `POST` | `/api/tft/reset` | Não | Reinicializa o controlador TFT |
| `GET` | `/api/tft/metrics` | Não | Métricas de FPS, decode/SPI ms, frames e DMA livre |

---

## Exemplos via `curl`

```bash
# 1. Consultar informações do sistema
curl -s -u admin:SUA_SENHA http://esp32cam.local/api/system | jq .

# 2. Capturar fotografia em 5 MP (QSXGA)
curl -s -u admin:SUA_SENHA "http://esp32cam.local/capture?res=QSXGA" -o foto_5mp.jpg

# 3. Alterar resolução de streaming e qualidade JPEG
curl -s -u admin:SUA_SENHA -X PATCH http://esp32cam.local/api/camera \
  -H "Content-Type: application/json" \
  -d '{"framesize":"SVGA","quality":10,"hmirror":false}'

# 4. Aplicar perfil Balanceado
curl -s -u admin:SUA_SENHA -X PATCH http://esp32cam.local/api/camera \
  -H "Content-Type: application/json" \
  -d '{"preset":"balanced"}'

# 5. Controlar LED WS2812 (desativar)
curl -s -u admin:SUA_SENHA -X POST http://esp32cam.local/api/led \
  -H "Content-Type: application/json" \
  -d '{"enabled":false}'
```

---

## Exemplo em Python (Integração com IA / OpenAI / Gemini / NVIDIA NIM / Mark I)

```python
import base64
import requests

ESP32CAM_URL = "http://esp32cam.local"
AUTH = ("admin", "SUA_SENHA")

# Captura imagem JPEG em HD ou QSXGA (5 MP)
resp = requests.get(f"{ESP32CAM_URL}/capture?res=HD", auth=AUTH, timeout=10)
resp.raise_for_status()
jpeg_bytes = resp.content

# Base64 pronto para enviar a APIs multimodais (OpenAI, Gemini, NVIDIA NIM, Llama Vision, etc.)
image_b64 = base64.b64encode(jpeg_bytes).decode("ascii")
print(f"Captured {len(jpeg_bytes)} bytes JPEG (base64 len={len(image_b64)})")
```

### Integração com Home Assistant (Generic Camera)
- **Still Image URL:** `http://esp32cam.local/capture`
- **Stream Source URL:** `http://esp32cam.local/stream`
- **Authentication:** `Basic` (`admin` / sua senha)
