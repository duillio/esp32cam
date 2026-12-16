(() => {
  'use strict';

  const state = {
    csrfToken: '',
    streaming: false,
    streamReconnectTimer: null,
    pollTimer: null,
    capabilities: null,
    cameraSettings: null,
    history: { fps: [], mem: [], rssi: [] },
    maxHistory: 30,
  };

  const $ = (id) => document.getElementById(id);

  // --------------------------------------------------------------------------
  // Toast & Confirm Helpers
  // --------------------------------------------------------------------------
  function toast(msg, type = 'ok') {
    const el = document.createElement('div');
    el.className = `toast ${type}`;
    el.textContent = msg;
    $('toast-container').appendChild(el);
    setTimeout(() => el.remove(), 3500);
  }

  function confirmDialog(title, message) {
    return new Promise((resolve) => {
      $('confirm-title').textContent = title;
      $('confirm-message').textContent = message;
      $('confirm-modal').classList.remove('hidden');
      const cleanup = (val) => {
        $('confirm-modal').classList.add('hidden');
        $('confirm-ok').onclick = null;
        $('confirm-cancel').onclick = null;
        resolve(val);
      };
      $('confirm-ok').onclick = () => cleanup(true);
      $('confirm-cancel').onclick = () => cleanup(false);
    });
  }

  // --------------------------------------------------------------------------
  // API Client with CSRF & Auth handling
  // --------------------------------------------------------------------------
  async function api(url, opts = {}) {
    const headers = Object.assign({}, opts.headers || {});
    if (opts.json !== undefined) {
      headers['Content-Type'] = 'application/json';
      opts.body = JSON.stringify(opts.json);
    }
    if (opts.method && opts.method !== 'GET' && state.csrfToken) {
      headers['X-CSRF-Token'] = state.csrfToken;
    }
    const resp = await fetch(url, { ...opts, headers, credentials: 'same-origin' });
    if (resp.status === 401) {
      showAuthOverlay();
      throw new Error('Autenticação necessária');
    }
    const ct = resp.headers.get('content-type') || '';
    const data = ct.includes('application/json') ? await resp.json() : await resp.text();
    if (!resp.ok) {
      throw new Error((data && data.error) ? data.error : `HTTP ${resp.status}`);
    }
    return data;
  }

  function showAuthOverlay(apActive = false) {
    stopStream();
    $('auth-overlay').classList.remove('hidden');
    $('ap-setup-banner').classList.toggle('hidden', !apActive);
    $('login-pass').focus();
  }

  // --------------------------------------------------------------------------
  // Formatters
  // --------------------------------------------------------------------------
  function fmtBytes(b) {
    if (!b || b < 0) return '0 B';
    if (b >= 1073741824) return (b / 1073741824).toFixed(2) + ' GB';
    if (b >= 1048576) return (b / 1048576).toFixed(1) + ' MB';
    if (b >= 1024) return (b / 1024).toFixed(1) + ' KB';
    return b + ' B';
  }

  function fmtUptime(sec) {
    const d = Math.floor(sec / 86400);
    const h = Math.floor((sec % 86400) / 3600);
    const m = Math.floor((sec % 3600) / 60);
    const s = Math.floor(sec % 60);
    return (d > 0 ? `${d}d ` : '') + `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}:${String(s).padStart(2, '0')}`;
  }

  // --------------------------------------------------------------------------
  // Tabs Navigation
  // --------------------------------------------------------------------------
  document.querySelectorAll('.tab').forEach((btn) => {
    btn.addEventListener('click', () => {
      document.querySelectorAll('.tab').forEach((b) => b.classList.remove('active'));
      document.querySelectorAll('.tab-panel').forEach((p) => p.classList.remove('active'));
      btn.classList.add('active');
      const target = btn.dataset.tab;
      $(`tab-${target}`).classList.add('active');
      if (target === 'gallery') loadGallery();
      if (target === 'tft') loadTftConfig();
      if (target === 'monitor') { pollSystem(); runGpioDiagnostics(); }
      if (target === 'admin') loadLogs();
    });
  });

  // --------------------------------------------------------------------------
  // Live Stream Controls
  // --------------------------------------------------------------------------
  function getStreamUrl() {
    // Dedicated MJPEG server runs on port 81 when served from ESP32 port 80
    const port = window.location.port;
    const base = (!port || port === '80')
      ? `${window.location.protocol}//${window.location.hostname}:81/stream`
      : '/stream';
    return `${base}?t=${Date.now()}`;
  }

  function startStream() {
    if (state.streaming) return;
    state.streaming = true;
    const img = $('stream-img');
    img.src = getStreamUrl();
    img.classList.remove('hidden');
    $('stream-placeholder').classList.add('hidden');
    $('live-indicator').className = 'live-pill online';
    $('live-indicator').innerHTML = '<span class="dot"></span>LIVE';
    $('btn-stream-start').disabled = true;
    $('btn-stream-stop').disabled = false;
  }

  function stopStream() {
    state.streaming = false;
    clearTimeout(state.streamReconnectTimer);
    const img = $('stream-img');
    img.src = '';
    img.classList.add('hidden');
    $('stream-placeholder').classList.remove('hidden');
    $('live-indicator').className = 'live-pill offline';
    $('live-indicator').innerHTML = '<span class="dot"></span>PAUSADO';
    $('btn-stream-start').disabled = false;
    $('btn-stream-stop').disabled = true;
  }

  $('stream-img').addEventListener('load', () => {
    if (!state.streaming) return;
    $('live-indicator').className = 'live-pill online';
    $('live-indicator').innerHTML = '<span class="dot"></span>LIVE';
  });

  $('stream-img').addEventListener('error', () => {
    if (!state.streaming) return;
    $('live-indicator').className = 'live-pill offline';
    $('live-indicator').innerHTML = '<span class="dot"></span>RECONECTANDO';
    clearTimeout(state.streamReconnectTimer);
    state.streamReconnectTimer = setTimeout(() => {
      if (state.streaming) $('stream-img').src = getStreamUrl();
    }, 2000);
  });

  $('btn-stream-start').onclick = startStream;
  $('btn-stream-stop').onclick = stopStream;

  $('btn-fullscreen').onclick = () => {
    const stage = $('video-stage');
    if (!document.fullscreenElement) {
      stage.requestFullscreen?.();
    } else {
      document.exitFullscreen?.();
    }
  };

  $('digital-zoom').addEventListener('input', (e) => {
    const z = parseFloat(e.target.value);
    $('val-zoom').textContent = `${z.toFixed(1)}x`;
    $('stream-img').style.transform = `scale(${z})`;
  });

  async function capturePhoto() {
    try {
      const res = await api('/api/gallery/capture', { method: 'POST' });
      if (res.mounted && res.ok) {
        toast(`Foto salva no microSD: ${res.name} (${fmtBytes(res.size)})`);
        loadGallery();
      } else {
        // Fallback: direct download from browser
        const a = document.createElement('a');
        a.href = `/capture?download=1&t=${Date.now()}`;
        a.download = `esp32cam_${Date.now()}.jpg`;
        document.body.appendChild(a);
        a.click();
        a.remove();
        toast('Sem microSD: download direto iniciado no navegador');
      }
    } catch (err) {
      toast(`Erro ao capturar: ${err.message}`, 'err');
    }
  }

  $('btn-capture-photo').onclick = capturePhoto;
  $('btn-gallery-capture').onclick = capturePhoto;
  $('btn-autofocus').onclick = async () => {
    try {
      const r = await api('/api/camera/autofocus', { method: 'POST' });
      toast(r.message || 'Autofoco acionado', r.ok ? 'ok' : 'err');
    } catch (err) {
      toast(err.message, 'err');
    }
  };

  // --------------------------------------------------------------------------
  // Camera Settings & Capabilities
  // --------------------------------------------------------------------------
  function populateSelect(sel, items, currentId) {
    sel.innerHTML = '';
    for (const r of items) {
      const opt = document.createElement('option');
      opt.value = r.id;
      opt.textContent = r.label;
      if (r.id === currentId) opt.selected = true;
      sel.appendChild(opt);
    }
  }

  async function loadCameraAndCapabilities() {
    const [caps, cfg] = await Promise.all([
      api('/api/camera/capabilities'),
      api('/api/camera'),
    ]);
    state.capabilities = caps;
    state.cameraSettings = cfg;

    populateSelect($('quick-stream-res'), caps.stream_resolutions || [], cfg.framesize);
    populateSelect($('cfg-framesize'), caps.stream_resolutions || [], cfg.framesize);
    populateSelect($('quick-photo-res'), caps.photo_resolutions || [], cfg.photo_framesize);
    populateSelect($('cfg-photo-framesize'), caps.photo_resolutions || [], cfg.photo_framesize);

    // Disable unsupported sensor controls dynamically
    if (caps.controls) {
      for (const [k, supported] of Object.entries(caps.controls)) {
        document.querySelectorAll(`[data-ctrl="${k}"]`).forEach((el) => {
          el.style.opacity = supported ? '1' : '0.4';
          el.querySelectorAll('input,select').forEach((inp) => { inp.disabled = !supported; });
        });
      }
    }
    syncCameraInputs(cfg);
  }

  function syncCameraInputs(cfg) {
    $('hud-res').textContent = cfg.framesize;
    $('quick-stream-res').value = cfg.framesize;
    $('quick-photo-res').value = cfg.photo_framesize;
    $('quick-quality').value = cfg.quality;
    $('val-quick-quality').textContent = cfg.quality;
    $('quick-hmirror').checked = !!cfg.hmirror;
    $('quick-vflip').checked = !!cfg.vflip;

    $('cfg-framesize').value = cfg.framesize;
    $('cfg-photo-framesize').value = cfg.photo_framesize;
    $('cfg-quality').value = cfg.quality;         $('val-cfg-quality').textContent = cfg.quality;
    $('cfg-brightness').value = cfg.brightness;   $('val-cfg-brightness').textContent = cfg.brightness;
    $('cfg-contrast').value = cfg.contrast;       $('val-cfg-contrast').textContent = cfg.contrast;
    $('cfg-saturation').value = cfg.saturation;   $('val-cfg-saturation').textContent = cfg.saturation;
    $('cfg-sharpness').value = cfg.sharpness;     $('val-cfg-sharpness').textContent = cfg.sharpness;
    $('cfg-ae-level').value = cfg.ae_level;       $('val-cfg-ae-level').textContent = cfg.ae_level;
    $('cfg-aec-value').value = cfg.aec_value;     $('val-cfg-aec-value').textContent = cfg.aec_value;
    $('cfg-agc-gain').value = cfg.agc_gain;       $('val-cfg-agc-gain').textContent = cfg.agc_gain;
    $('cfg-wb-mode').value = cfg.wb_mode;
    $('cfg-effect').value = cfg.special_effect;
    $('cfg-xclk').value = cfg.xclk_mhz || 20;     $('val-cfg-xclk').textContent = cfg.xclk_mhz || 20;

    $('cfg-aec').checked = !!cfg.aec;
    $('cfg-aec2').checked = !!cfg.aec2;
    $('cfg-agc').checked = !!cfg.agc;
    $('cfg-awb').checked = !!cfg.awb;
    $('cfg-hmirror').checked = !!cfg.hmirror;
    $('cfg-vflip').checked = !!cfg.vflip;
    $('cfg-lenc').checked = !!cfg.lenc;
    $('cfg-bpc').checked = !!cfg.bpc;
    $('cfg-wpc').checked = !!cfg.wpc;
  }

  async function patchCamera(payload, silent = false) {
    try {
      const updated = await api('/api/camera', { method: 'PATCH', json: payload });
      state.cameraSettings = updated;
      syncCameraInputs(updated);
      if (!silent) toast('Configurações da câmera atualizadas');
    } catch (err) {
      toast(`Erro: ${err.message}`, 'err');
    }
  }

  // Quick controls bindings
  $('quick-stream-res').onchange = (e) => patchCamera({ framesize: e.target.value, persist: true });
  $('quick-photo-res').onchange = (e) => patchCamera({ photo_framesize: e.target.value, persist: true });
  $('quick-quality').oninput = (e) => { $('val-quick-quality').textContent = e.target.value; };
  $('quick-quality').onchange = (e) => patchCamera({ quality: Number(e.target.value), persist: true });
  $('quick-hmirror').onchange = (e) => patchCamera({ hmirror: e.target.checked, persist: true });
  $('quick-vflip').onchange = (e) => patchCamera({ vflip: e.target.checked, persist: true });

  document.querySelectorAll('.preset-btn').forEach((btn) => {
    btn.onclick = () => {
      document.querySelectorAll('.preset-btn').forEach((b) => b.classList.remove('active'));
      btn.classList.add('active');
      patchCamera({ preset: btn.dataset.preset });
    };
  });

  // Full camera settings live slider readouts
  [
    ['cfg-quality', 'val-cfg-quality'], ['cfg-brightness', 'val-cfg-brightness'],
    ['cfg-contrast', 'val-cfg-contrast'], ['cfg-saturation', 'val-cfg-saturation'],
    ['cfg-sharpness', 'val-cfg-sharpness'], ['cfg-ae-level', 'val-cfg-ae-level'],
    ['cfg-aec-value', 'val-cfg-aec-value'], ['cfg-agc-gain', 'val-cfg-agc-gain'],
    ['cfg-xclk', 'val-cfg-xclk'],
  ].forEach(([inp, val]) => {
    $(inp).oninput = (e) => { $(val).textContent = e.target.value; };
  });

  $('btn-cam-save').onclick = () => patchCamera({
    framesize: $('cfg-framesize').value,
    photo_framesize: $('cfg-photo-framesize').value,
    quality: Number($('cfg-quality').value),
    brightness: Number($('cfg-brightness').value),
    contrast: Number($('cfg-contrast').value),
    saturation: Number($('cfg-saturation').value),
    sharpness: Number($('cfg-sharpness').value),
    ae_level: Number($('cfg-ae-level').value),
    aec_value: Number($('cfg-aec-value').value),
    agc_gain: Number($('cfg-agc-gain').value),
    wb_mode: Number($('cfg-wb-mode').value),
    special_effect: Number($('cfg-effect').value),
    xclk_mhz: Number($('cfg-xclk').value),
    aec: $('cfg-aec').checked,
    aec2: $('cfg-aec2').checked,
    agc: $('cfg-agc').checked,
    awb: $('cfg-awb').checked,
    hmirror: $('cfg-hmirror').checked,
    vflip: $('cfg-vflip').checked,
    lenc: $('cfg-lenc').checked,
    bpc: $('cfg-bpc').checked,
    wpc: $('cfg-wpc').checked,
    persist: true,
  });

  $('btn-cam-defaults').onclick = async () => {
    if (await confirmDialog('Restaurar Padrões', 'Deseja restaurar todas as configurações da câmera para os valores padrão?')) {
      patchCamera({ restore_defaults: true });
    }
  };

  // --------------------------------------------------------------------------
  // Gallery
  // --------------------------------------------------------------------------
  async function loadGallery() {
    try {
      const data = await api('/api/gallery');
      const grid = $('gallery-grid');
      grid.innerHTML = '';

      if (!data.mounted) {
        $('sd-status-text').textContent = 'microSD não montado';
        $('sd-usage-wrap').classList.add('hidden');
        $('no-sd-notice').classList.remove('hidden');
        return;
      }

      $('no-sd-notice').classList.add('hidden');
      $('sd-usage-wrap').classList.remove('hidden');
      const pct = data.total_bytes > 0 ? Math.round((data.used_bytes / data.total_bytes) * 100) : 0;
      $('sd-usage-bar').style.width = `${pct}%`;
      $('sd-usage-label').textContent = `${fmtBytes(data.used_bytes)} / ${fmtBytes(data.total_bytes)} (${fmtBytes(data.free_bytes)} livres)`;
      $('sd-status-text').textContent = `${data.photos.length} fotografia(s) armazenada(s)`;

      if (data.photos.length === 0) {
        grid.innerHTML = '<p class="muted">Nenhuma fotografia salva ainda.</p>';
        return;
      }

      for (const p of data.photos) {
        const card = document.createElement('div');
        card.className = 'photo-card';
        const dt = p.mtime > 1000000000 ? new Date(p.mtime * 1000).toLocaleString('pt-BR') : 'Sem NTP';
        card.innerHTML = `
          <img class="photo-thumb" src="${p.url}" loading="lazy" alt="${p.name}">
          <div class="photo-meta">
            <span class="photo-name">${p.name}</span>
            <span class="photo-sub">${fmtBytes(p.size)} &bull; ${dt}</span>
          </div>
          <div class="photo-actions">
            <a class="btn btn-secondary btn-sm" href="${p.url}&download=1" download="${p.name}">Baixar</a>
            <button class="btn btn-danger btn-sm btn-del">Excluir</button>
          </div>
        `;
        card.querySelector('.photo-thumb').onclick = () => {
          $('lightbox-title').textContent = p.name;
          $('lightbox-img').src = p.url;
          $('lightbox-download').href = `${p.url}&download=1`;
          $('lightbox-download').download = p.name;
          $('lightbox-modal').classList.remove('hidden');
        };
        card.querySelector('.btn-del').onclick = async () => {
          if (await confirmDialog('Excluir Fotografia', `Deseja excluir permanentemente "${p.name}"?`)) {
            await api(`/api/gallery?file=${encodeURIComponent(p.name)}`, { method: 'DELETE' });
            toast(`Foto removida: ${p.name}`);
            loadGallery();
          }
        };
        grid.appendChild(card);
      }
    } catch (err) {
      toast(`Erro ao carregar galeria: ${err.message}`, 'err');
    }
  }

  $('btn-gallery-refresh').onclick = loadGallery;
  $('lightbox-close').onclick = () => $('lightbox-modal').classList.add('hidden');

  // --------------------------------------------------------------------------
  // System Monitoring & Lightweight Canvas Charts
  // --------------------------------------------------------------------------
  function drawChart(canvasId, values, color, minVal, maxVal, unit) {
    const canvas = $(canvasId);
    if (!canvas) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width, h = canvas.height;
    ctx.clearRect(0, 0, w, h);

    // Subtle grid
    ctx.strokeStyle = '#1e293b';
    ctx.lineWidth = 1;
    for (let i = 1; i < 4; i++) {
      const y = (h / 4) * i;
      ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    }
    if (values.length < 2) return;

    const lo = minVal !== null ? minVal : Math.min(...values) * 0.9;
    const hi = maxVal !== null ? maxVal : Math.max(...values, lo + 1) * 1.1;
    const span = (hi - lo) || 1;

    ctx.strokeStyle = color;
    ctx.lineWidth = 2;
    ctx.beginPath();
    values.forEach((v, i) => {
      const x = (i / (state.maxHistory - 1)) * (w - 16) + 8;
      const y = h - 14 - ((v - lo) / span) * (h - 28);
      if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    });
    ctx.stroke();

    const last = values[values.length - 1];
    ctx.fillStyle = '#e6edf7';
    ctx.font = '11px ui-monospace, monospace';
    ctx.fillText(`${last.toFixed(1)} ${unit}`, 8, 14);
  }

  async function pollSystem() {
    try {
      const d = await api('/api/system');
      $('header-ip').textContent = d.network.ip || d.network.ap_ip;
      $('header-rssi').textContent = d.network.sta_connected ? `${d.network.rssi} dBm` : 'AP Mode';
      $('header-badge').textContent = d.camera.initialized ? `${d.camera.sensor}` : 'Câmera Offline';
      $('header-badge').className = `pill ${d.camera.initialized ? 'pill-ok' : 'pill-err'}`;

      $('hud-fps').textContent = `WEB ${d.camera.fps_current.toFixed(1)} FPS`;
      if (d.tft) {
        const tftLive = !!d.tft.streaming_camera;
        $('tft-live-indicator').className = `live-pill ${tftLive ? 'online' : 'offline'}`;
        $('tft-live-indicator').innerHTML = `<span class="dot"></span>${tftLive ? 'TFT LIVE' : (d.tft.initialized ? 'TFT READY' : 'TFT OFF')}`;
        $('hud-tft-fps').textContent = `TFT ${(d.tft.fps_current || 0).toFixed(1)} FPS`;
        $('hud-tft-lat').textContent = `Render ${(d.tft.render_ms || 0).toFixed(0)} ms`;
        $('hud-tft-drop').textContent = `Drop ${d.tft.frames_dropped || 0}`;

        const liveBtn = $('btn-tft-toggle-live');
        if (liveBtn) {
          liveBtn.disabled = !d.tft.supported;
          liveBtn.textContent = tftLive ? 'Parar TFT' : 'Exibir no TFT';
          liveBtn.className = tftLive ? 'btn btn-danger' : 'btn btn-accent';
          liveBtn.dataset.active = tftLive ? '1' : '0';
        }

        $('mon-tft-state').textContent = d.tft.supported ? `${d.tft.controller} (${d.tft.initialized ? 'OK' : 'ERR'})` : 'Desabilitado (Standard)';
        $('mon-tft-sub').textContent = d.tft.supported ? `${d.tft.spi_freq_mhz} MHz • ${d.tft.width}×${d.tft.height} • Modo: ${d.tft.mode}` : 'GPIO40 reservado p/ microSD';
        $('mon-tft-fps').textContent = `${(d.tft.fps_avg || 0).toFixed(1)} / ${(d.tft.fps_min || 0).toFixed(1)} / ${(d.tft.fps_max || 0).toFixed(1)}`;
        $('mon-tft-lat').textContent = `Decode: ${(d.tft.decode_ms || 0).toFixed(1)}ms • SPI: ${(d.tft.spi_ms || 0).toFixed(1)}ms`;
        $('mon-tft-frames').textContent = `${d.tft.frames_rendered || 0} ok / ${d.tft.frames_dropped || 0} drop`;
        $('mon-tft-dma').textContent = `DMA Livre: ${fmtBytes(d.tft.dma_free_bytes || 0)} • Erros: ${d.tft.comm_errors || 0}`;
      }

      $('mon-cpu').textContent = `${d.cpu.model} (${d.cpu.cores}c)`;
      $('mon-cpu-sub').textContent = `${d.cpu.freq_mhz} MHz • Rev ${d.cpu.revision}`;
      $('mon-cam').textContent = d.camera.sensor;
      $('mon-cam-sub').textContent = `PID 0x${(d.camera.pid || 0).toString(16).toUpperCase()} • ${d.camera.initialized ? 'OK' : 'Erro'}`;
      $('mon-fw').textContent = `v${d.fw_version}`;
      $('mon-fw-sub').textContent = `${d.idf_version} • ${d.ota_partition}`;
      $('mon-temp').textContent = d.cpu.temp_supported ? `${d.cpu.temp_c.toFixed(1)} °C` : 'N/A';
      $('mon-uptime').textContent = `Uptime: ${fmtUptime(d.cpu.uptime_sec)}`;
      $('mon-heap').textContent = fmtBytes(d.memory.heap_free);
      $('mon-heap-sub').textContent = `Total: ${fmtBytes(d.memory.heap_total)} • Mín: ${fmtBytes(d.memory.heap_min_free)}`;
      $('mon-psram').textContent = fmtBytes(d.memory.psram_free);
      $('mon-psram-sub').textContent = `Total: ${fmtBytes(d.memory.psram_total)}`;
      $('mon-flash').textContent = fmtBytes(d.memory.flash_total);
      $('mon-sd').textContent = d.storage.mounted ? `SD: ${fmtBytes(d.storage.free_bytes)} livres` : 'SD: Não montado';
      $('mon-fps').textContent = `${d.camera.fps_current.toFixed(1)} / ${d.camera.fps_avg.toFixed(1)} FPS`;
      $('mon-frames').textContent = `Frames: ${d.camera.frames_captured} • Erros: ${d.camera.capture_errors} • Clientes: ${d.camera.stream_clients}`;
      $('mon-wifi-ip').textContent = d.network.ip || d.network.ap_ip;
      $('mon-wifi-sub').textContent = `SSID: ${d.network.ssid || 'ESP32CAM-SETUP'} • ${d.network.hostname}.local`;
      $('mon-mac').textContent = d.network.mac;
      $('mon-rssi').textContent = d.network.sta_connected ? `Sinal: ${d.network.rssi} dBm` : 'Modo AP';
      $('about-version').textContent = d.fw_version;

      // Sync network form once if empty
      if (!$('net-host').dataset.loaded) {
        $('net-ssid').value = d.network.ssid || '';
        $('net-host').value = d.network.hostname || 'esp32cam';
        $('mdns-preview').textContent = `${$('net-host').value}.local`;
        $('net-ntp').value = d.network.ntp_server || 'pool.ntp.org';
        $('net-tz').value = d.network.timezone || 'BRT3';
        $('net-static').checked = !!d.network.use_static_ip;
        $('static-ip-fields').classList.toggle('hidden', !d.network.use_static_ip);
        $('net-ip').value = d.network.static_ip || '';
        $('net-gw').value = d.network.gateway || '';
        $('net-mask').value = d.network.netmask || '255.255.255.0';
        $('net-dns').value = d.network.dns || '8.8.8.8';
        $('led-enabled').checked = !!d.led.enabled;
        $('net-host').dataset.loaded = '1';
      }

      // Push chart history
      const push = (arr, v) => { arr.push(v); if (arr.length > state.maxHistory) arr.shift(); };
      push(state.history.fps, d.camera.fps_current);
      push(state.history.mem, d.memory.heap_free / 1024);
      push(state.history.rssi, d.network.sta_connected ? d.network.rssi : -100);

      drawChart('chart-fps', state.history.fps, '#3b82f6', 0, null, 'FPS');
      drawChart('chart-mem', state.history.mem, '#10b981', 0, null, 'KB');
      drawChart('chart-rssi', state.history.rssi, '#f59e0b', -100, -30, 'dBm');
    } catch (_) { /* handled by api() */ }
  }

  // --------------------------------------------------------------------------
  // Network Tab
  // --------------------------------------------------------------------------
  $('net-static').onchange = (e) => $('static-ip-fields').classList.toggle('hidden', !e.target.checked);
  $('net-host').oninput = (e) => { $('mdns-preview').textContent = `${e.target.value || 'esp32cam'}.local`; };

  $('btn-wifi-scan').onclick = async () => {
    const btn = $('btn-wifi-scan');
    btn.disabled = true; btn.textContent = 'Buscando...';
    try {
      const data = await api('/api/wifi/scan');
      const list = $('wifi-list');
      list.innerHTML = '';
      if (!data.networks || data.networks.length === 0) {
        list.innerHTML = '<p class="muted">Nenhuma rede encontrada.</p>';
      } else {
        for (const n of data.networks) {
          const item = document.createElement('div');
          item.className = 'wifi-item';
          item.innerHTML = `<strong>${n.ssid}</strong><span class="mono muted">${n.rssi} dBm • Ch ${n.channel} ${n.encrypted ? '🔒' : '🔓'}</span>`;
          item.onclick = () => { $('net-ssid').value = n.ssid; $('net-pass').focus(); };
          list.appendChild(item);
        }
      }
    } catch (err) {
      toast(`Erro ao escanear: ${err.message}`, 'err');
    } finally {
      btn.disabled = false; btn.textContent = 'Buscar Redes';
    }
  };

  $('wifi-form').onsubmit = async (e) => {
    e.preventDefault();
    try {
      const res = await api('/api/wifi/config', {
        method: 'POST',
        json: {
          ssid: $('net-ssid').value.trim(),
          password: $('net-pass').value,
          use_static_ip: $('net-static').checked,
          static_ip: $('net-ip').value.trim(),
          gateway: $('net-gw').value.trim(),
          netmask: $('net-mask').value.trim(),
          dns: $('net-dns').value.trim(),
          hostname: $('net-host').value.trim(),
          ntp_server: $('net-ntp').value.trim(),
          timezone: $('net-tz').value,
        },
      });
      toast(res.message || 'Rede configurada com sucesso!');
    } catch (err) {
      toast(`Falha ao configurar rede: ${err.message}`, 'err');
    }
  };

  // --------------------------------------------------------------------------
  // Administration Tab
  // --------------------------------------------------------------------------
  $('pwd-form').onsubmit = async (e) => {
    e.preventDefault();
    const cur = $('pwd-current').value;
    const nxt = $('pwd-new').value;
    const cfm = $('pwd-confirm').value;
    if (nxt !== cfm) return toast('As senhas não conferem', 'err');
    try {
      const res = await api('/api/auth/password', {
        method: 'POST',
        json: { current_password: cur, new_password: nxt },
      });
      toast(res.message || 'Senha alterada!');
      $('pwd-form').reset();
      showAuthOverlay();
    } catch (err) {
      toast(err.message, 'err');
    }
  };

  $('led-bright').oninput = (e) => { $('val-led-bright').textContent = `${e.target.value}%`; };
  $('btn-led-apply').onclick = async () => {
    const hex = $('led-color').value;
    const r = parseInt(hex.slice(1, 3), 16);
    const g = parseInt(hex.slice(3, 5), 16);
    const b = parseInt(hex.slice(5, 7), 16);
    try {
      await api('/api/led', {
        method: 'POST',
        json: {
          enabled: $('led-enabled').checked,
          mode: $('led-mode').value,
          r, g, b,
          brightness: Number($('led-bright').value),
        },
      });
      toast('LED atualizado');
    } catch (err) {
      toast(err.message, 'err');
    }
  };

  $('btn-ota-upload').onclick = () => {
    const file = $('ota-file').files[0];
    if (!file || !file.name.endsWith('.bin')) {
      return toast('Selecione um arquivo .bin válido', 'err');
    }
    const wrap = $('ota-progress-wrap');
    const bar = $('ota-progress-bar');
    const lbl = $('ota-progress-label');
    wrap.classList.remove('hidden');
    bar.style.width = '0%'; lbl.textContent = '0%';

    const xhr = new XMLHttpRequest();
    xhr.open('POST', '/api/ota', true);
    if (state.csrfToken) xhr.setRequestHeader('X-CSRF-Token', state.csrfToken);
    xhr.upload.onprogress = (ev) => {
      if (ev.lengthComputable) {
        const pct = Math.round((ev.loaded / ev.total) * 100);
        bar.style.width = `${pct}%`;
        lbl.textContent = `${pct}%`;
      }
    };
    xhr.onload = () => {
      try {
        const res = JSON.parse(xhr.responseText);
        if (xhr.status >= 200 && xhr.status < 300 && res.ok) {
          toast(res.message || 'OTA concluído! Reiniciando...');
        } else {
          toast(res.error || 'Erro no OTA', 'err');
        }
      } catch {
        toast('Resposta inválida do servidor OTA', 'err');
      }
    };
    xhr.onerror = () => toast('Falha de rede durante upload OTA', 'err');
    xhr.send(file);
  };

  $('btn-cfg-export').onclick = () => { window.location.href = '/api/config/export'; };
  $('cfg-import-file').onchange = async (e) => {
    const file = e.target.files[0];
    if (!file) return;
    try {
      const parsed = JSON.parse(await file.text());
      await api('/api/config/import', { method: 'POST', json: parsed });
      toast('Configurações importadas!');
      loadCameraAndCapabilities();
    } catch (err) {
      toast(`Falha ao importar: ${err.message}`, 'err');
    }
    e.target.value = '';
  };

  $('btn-reboot').onclick = async () => {
    if (await confirmDialog('Reiniciar ESP32CAM', 'Deseja reiniciar o dispositivo agora?')) {
      await api('/api/reboot', { method: 'POST' });
      toast('Dispositivo reiniciando...');
    }
  };

  $('btn-factory-reset').onclick = async () => {
    if (await confirmDialog('Restaurar Padrões de Fábrica', 'Todas as configurações (Wi-Fi, câmera e senha) serão apagadas. Continuar?')) {
      await api('/api/reset', { method: 'POST' });
      toast('Restauração iniciada. Dispositivo reiniciando em modo ESP32CAM-SETUP.');
    }
  };

  async function loadLogs() {
    try {
      const lvl = $('log-level').value;
      const data = await api(`/api/logs?level=${encodeURIComponent(lvl)}&limit=120`);
      $('logs-output').textContent = data.logs || '(sem logs)';
    } catch (err) {
      $('logs-output').textContent = `Erro: ${err.message}`;
    }
  }
  $('btn-logs-refresh').onclick = loadLogs;
  $('log-level').onchange = loadLogs;

  // --------------------------------------------------------------------------
  // Auth Login & Logout
  // --------------------------------------------------------------------------
  $('login-form').onsubmit = async (e) => {
    e.preventDefault();
    $('login-error').classList.add('hidden');
    try {
      const res = await fetch('/api/auth/login', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        credentials: 'same-origin',
        body: JSON.stringify({ password: $('login-pass').value }),
      });
      const data = await res.json();
      if (!res.ok) throw new Error(data.error || 'Falha no login');
      state.csrfToken = data.csrf_token || '';
      $('login-pass').value = '';
      $('auth-overlay').classList.add('hidden');
      $('default-pwd-banner').classList.toggle('hidden', !data.is_default_password);
      await bootAuthenticated();
    } catch (err) {
      $('login-error').textContent = err.message;
      $('login-error').classList.remove('hidden');
    }
  };

  $('btn-logout').onclick = async () => {
    try { await api('/api/auth/logout', { method: 'POST' }); } catch (_) {}
    state.csrfToken = '';
    clearInterval(state.pollTimer);
    showAuthOverlay();
  };

  // --------------------------------------------------------------------------
  // Full 49-GPIO Hardware Diagnostics (Free pins + Camera DVP + System)
  // --------------------------------------------------------------------------
  let lastGpioDiag = null;
  let gpioFilter = 'all';

  function renderGpioPins() {
    const grid = $('gpio-pins-grid');
    if (!grid || !lastGpioDiag) return;
    grid.innerHTML = '';

    const pins = (lastGpioDiag.pins || []).filter((p) => {
      if (gpioFilter === 'all') return true;
      if (gpioFilter === 'free') return p.category === 'free';
      if (gpioFilter === 'camera') return p.category === 'camera';
      if (gpioFilter === 'system') return ['storage', 'led', 'reserved'].includes(p.category);
      if (gpioFilter === 'error') return ['SHORT', 'STUCK_LOW', 'STUCK_HIGH', 'ERROR'].includes(p.status);
      return true;
    });

    if (pins.length === 0) {
      grid.innerHTML = '<p class="muted">Nenhum GPIO neste filtro.</p>';
      return;
    }

    for (const p of pins) {
      const isErr = ['SHORT', 'STUCK_LOW', 'STUCK_HIGH', 'ERROR'].includes(p.status);
      const isOk = p.status === 'OK';
      const pillClass = isErr ? 'pill-err' : isOk ? 'pill-ok' : 'pill-muted';
      const statusLabel = {
        OK: 'OK',
        SHORT: 'CURTO',
        STUCK_LOW: 'TRAVADO 0V',
        STUCK_HIGH: 'TRAVADO 3.3V',
        RESERVED: 'RESERVADO',
        NO_CARD: 'SEM SD',
        ERROR: 'ERRO',
      }[p.status] || p.status;

      const card = document.createElement('div');
      card.className = `gpio-pin-card ${isErr ? 'err' : isOk ? 'ok' : ''}`;
      const barHtml = (typeof p.ones_pct === 'number')
        ? `<div class="gpio-bar"><div class="gpio-bar-fill" style="width:${Math.min(100, Math.max(2, p.ones_pct))}%"></div></div>`
        : '';
      card.innerHTML = `
        <div class="gpio-pin-top">
          <span>GPIO ${p.gpio}</span>
          <span class="pill ${pillClass}">${statusLabel}</span>
        </div>
        <div style="font-size:12px;font-weight:600">${p.func}</div>
        <div class="mono muted" style="font-size:11px">${p.detail || ''}</div>
        ${barHtml}
      `;
      grid.appendChild(card);
    }
  }

  document.querySelectorAll('.gpio-filter').forEach((btn) => {
    btn.onclick = () => {
      document.querySelectorAll('.gpio-filter').forEach((b) => b.classList.remove('active'));
      btn.classList.add('active');
      gpioFilter = btn.dataset.filter;
      renderGpioPins();
    };
  });

  async function runGpioDiagnostics() {
    const btn = $('btn-gpio-diag');
    if (btn) { btn.disabled = true; btn.textContent = 'Testando 49 GPIOs...'; }
    try {
      const d = await api('/api/gpio/diagnostics');
      lastGpioDiag = d;
      const ok = d.overall_status === 'OK';
      $('gpio-diag-badge').textContent = ok ? 'OK — Sem Curtos' : 'FALHA / CURTO DETECTADO';
      $('gpio-diag-badge').className = `pill ${ok ? 'pill-ok' : 'pill-err'}`;
      $('gpio-diag-summary').textContent = d.summary || '';

      const topBanner = $('gpio-alert-banner');
      if (!ok) {
        topBanner.innerHTML = `<strong>Alerta de Hardware (GPIOs):</strong> ${d.summary}`;
        topBanner.classList.remove('hidden');
      } else {
        topBanner.classList.add('hidden');
      }

      const shortsBox = $('gpio-shorts-box');
      if (d.shorts && d.shorts.length > 0) {
        shortsBox.innerHTML = '<strong>Curtos detectados:</strong> ' + d.shorts.map(
          (s) => `${s.func_a || s.pin_a} (GPIO ${s.gpio_a}) ↔ ${s.func_b || s.pin_b} (GPIO ${s.gpio_b})`
        ).join(' &bull; ');
        shortsBox.classList.remove('hidden');
      } else {
        shortsBox.classList.add('hidden');
      }

      renderGpioPins();

      if (d.jpeg_header_hex) {
        $('gpio-hdr-meta').textContent = `JPEG ${d.jpeg_valid ? 'VÁLIDO' : 'CORROMPIDO'} (${d.frame_bytes || 0} bytes) • Header: ${d.jpeg_header_hex}`;
      }
    } catch (err) {
      $('gpio-diag-badge').textContent = 'Erro na consulta';
      $('gpio-diag-badge').className = 'pill pill-err';
      $('gpio-diag-summary').textContent = `Falha ao executar diagnóstico: ${err.message}`;
      toast(`Erro no diagnóstico GPIO: ${err.message}`, 'err');
    } finally {
      if (btn) { btn.disabled = false; btn.textContent = 'Testar Todos os GPIOs'; }
    }
  }
  $('btn-gpio-diag').onclick = runGpioDiagnostics;

  // --------------------------------------------------------------------------
  // TFT Display Tab & Live Camera Integration (v1.1.0)
  // --------------------------------------------------------------------------
  async function loadTftConfig() {
    try {
      const c = await api('/api/tft/status');
      const sup = !!c.supported;
      $('tft-unsupported-banner').classList.toggle('hidden', sup);
      $('tft-badge').textContent = !sup ? 'Standard (Sem TFT)' : (c.initialized ? `${c.controller} OK` : 'Erro Driver');
      $('tft-badge').className = `pill ${!sup ? 'pill-warn' : (c.initialized ? 'pill-ok' : 'pill-err')}`;
      if (!sup) return;

      $('tft-controller').value = c.controller || 'ST7789';
      $('tft-rotation').value = String(c.rotation ?? 90);
      $('tft-fps').value = String(c.target_fps ?? 15);
      $('tft-spi').value = String(c.spi_freq_mhz ?? 20);
      $('tft-mode-select').value = c.mode || 'system_info';
      $('tft-hmirror').checked = !!c.hmirror;
      $('tft-vflip').checked = !!c.vflip;
      $('tft-invert').checked = !!c.invert_colors;
      $('tft-bgr').checked = !!c.bgr_order;
      $('tft-fill').checked = !!c.fill_screen;
    } catch (_) {}
  }

  $('btn-tft-toggle-live').onclick = async () => {
    const active = $('btn-tft-toggle-live').dataset.active === '1';
    try {
      await api(active ? '/api/tft/stream/stop' : '/api/tft/stream/start', { method: 'POST' });
      toast(active ? 'Transmissão no TFT interrompida' : 'Câmera exibindo no Display TFT!');
      pollSystem();
    } catch (err) {
      toast(err.message, 'err');
    }
  };

  $('btn-tft-enable').onclick = async () => { try { await api('/api/tft/enable', { method: 'POST' }); toast('Display TFT habilitado'); pollSystem(); } catch (e) { toast(e.message, 'err'); } };
  $('btn-tft-disable').onclick = async () => { try { await api('/api/tft/disable', { method: 'POST' }); toast('Display TFT desabilitado'); pollSystem(); } catch (e) { toast(e.message, 'err'); } };
  $('btn-tft-cam-start').onclick = async () => { try { await api('/api/tft/stream/start', { method: 'POST' }); toast('Câmera ao vivo iniciada no TFT'); pollSystem(); } catch (e) { toast(e.message, 'err'); } };
  $('btn-tft-cam-stop').onclick = async () => { try { await api('/api/tft/stream/stop', { method: 'POST' }); toast('Câmera no TFT parada'); pollSystem(); } catch (e) { toast(e.message, 'err'); } };
  $('btn-tft-clear').onclick = async () => { try { await api('/api/tft/mode', { method: 'POST', json: { mode: 'black' } }); toast('Tela limpa'); } catch (e) { toast(e.message, 'err'); } };
  $('btn-tft-reset').onclick = async () => { try { await api('/api/tft/reset', { method: 'POST' }); toast('Controlador TFT reinicializado'); loadTftConfig(); } catch (e) { toast(e.message, 'err'); } };
  $('btn-tft-mode-apply').onclick = async () => {
    try {
      await api('/api/tft/mode', { method: 'POST', json: { mode: $('tft-mode-select').value } });
      toast('Modo do display atualizado');
      pollSystem();
    } catch (e) { toast(e.message, 'err'); }
  };
  $('btn-tft-cfg-save').onclick = async () => {
    try {
      await api('/api/tft/config', {
        method: 'POST',
        json: {
          controller: $('tft-controller').value,
          rotation: Number($('tft-rotation').value),
          target_fps: Number($('tft-fps').value),
          spi_freq_mhz: Number($('tft-spi').value),
          hmirror: $('tft-hmirror').checked,
          vflip: $('tft-vflip').checked,
          invert_colors: $('tft-invert').checked,
          bgr_order: $('tft-bgr').checked,
          fill_screen: $('tft-fill').checked,
        },
      });
      toast('Configurações do TFT salvas na NVS');
      loadTftConfig();
    } catch (e) { toast(e.message, 'err'); }
  };

  document.querySelectorAll('.tft-test-btn').forEach((btn) => {
    btn.onclick = async () => {
      const test = btn.dataset.test;
      $('tft-test-output').textContent = `Executando teste "${test}" no display TFT...`;
      try {
        const res = await api('/api/tft/test', { method: 'POST', json: { test } });
        $('tft-test-output').textContent = JSON.stringify(res, null, 2);
        toast(res.ok ? `Teste "${test}" concluído` : `Falha no teste "${test}"`, res.ok ? 'ok' : 'err');
      } catch (e) {
        $('tft-test-output').textContent = `Erro: ${e.message}`;
        toast(e.message, 'err');
      }
    };
  });

  // --------------------------------------------------------------------------
  // Bootstrap
  // --------------------------------------------------------------------------
  async function bootAuthenticated() {
    await loadCameraAndCapabilities();
    await pollSystem();
    loadTftConfig();
    runGpioDiagnostics();
    clearInterval(state.pollTimer);
    state.pollTimer = setInterval(pollSystem, 2500);
  }

  async function init() {
    try {
      const st = await (await fetch('/api/status', { credentials: 'same-origin' })).json();
      if (!st.authenticated) {
        showAuthOverlay(st.ap_active);
        return;
      }
      state.csrfToken = st.csrf_token || '';
      $('default-pwd-banner').classList.toggle('hidden', !st.is_default_password);
      await bootAuthenticated();
    } catch (err) {
      toast('Não foi possível conectar ao ESP32CAM', 'err');
    }
  }

  init();
})();
