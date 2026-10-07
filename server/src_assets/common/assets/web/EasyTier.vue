<template>
  <section v-if="state.supported" class="card card-body">
    <h2 class="h4">EasyTier · экспериментальный режим</h2>
    <p class="text-body-secondary">Частная сеть для соединения через интернет. После подключения сохраняются вход и права пользователей Beam.</p>
    <div v-if="error" class="alert alert-danger" role="alert">{{ error }}</div>
    <p v-if="!state.installed" class="alert alert-info">Выберите модуль EasyTier в установщике сервера или установите его отдельно.</p>
    <div class="d-flex flex-wrap gap-2 mb-2">
      <button class="btn btn-primary" :disabled="busy || checking || state.running || !state.installed" @click="checkNodes(true)">{{ checking ? 'Проверяем соединения…' : 'Подобрать рабочие узлы' }}</button>
      <button class="btn btn-outline-secondary" :disabled="busy || checking || state.running || !state.installed || !settings.peers.trim()" @click="checkNodes(false)">Проверить текущий список</button>
    </div>
    <p class="form-text">Подбор получает обновляемый список адресов и проверяет соединение EasyTier. При недоступности списка используются резервные адреса. Проверка доступна при отключённой сети.</p>
    <div v-if="nodeCheck.nodes?.length" class="table-responsive"><table class="table table-sm"><thead><tr><th>Узел</th><th>Соединение</th><th>Пинг узла</th></tr></thead><tbody><tr v-for="node in nodeCheck.nodes" :key="node.uri"><td class="text-break">{{ node.uri }}</td><td :class="node.reachable ? 'text-success' : 'text-body-secondary'">{{ node.reachable ? 'Доступен' : 'Не отвечает' }}</td><td>{{ node.reachable && node.latency_ms > 0 ? Math.round(node.latency_ms) + ' мс' : '—' }}</td></tr></tbody></table></div>
    <p v-if="nodeCheck.error" class="text-danger">Проверка не запустилась. Установите обновлённый модуль Beam EasyTier.</p>
    <p v-if="!checking && nodeCheck.nodes?.length && !nodeCheck.recommended" class="text-danger">Общие узлы не ответили. Проверьте доступ в интернет или укажите адрес своей ноды.</p>
    <div class="row g-3">
      <div class="col-lg-8">
        <label for="easyTierPeers" class="form-label fw-semibold">Общий список узлов сервера и клиента</label>
        <textarea id="easyTierPeers" class="form-control" rows="4" v-model="settings.peers" :disabled="state.running || checking" placeholder="tcp://node.example:11010" spellcheck="false"></textarea>
        <div class="form-text">После подбора сохраните сеть и передайте новое приглашение клиенту. Ключ сети и пользователи сохраняются. Адреса можно задать вручную; несколько узлов обеспечивают запасной путь. Скорость публичного ретранслятора зависит от его нагрузки.</div>
      </div>
      <div class="col-lg-4">
        <label for="easyTierPort" class="form-label fw-semibold">Порт своей ноды (UDP)</label>
        <input id="easyTierPort" class="form-control" type="number" min="1024" max="65535" v-model.number="settings.listen" :disabled="state.running || checking">
        <div class="form-text">Для прямого подключения по публичному IPv4 переадресуйте этот порт на сервер.</div>
      </div>
    </div>
    <div class="form-check form-switch my-3">
      <input id="easyTierDirect" class="form-check-input" type="checkbox" v-model="settings.direct_only" :disabled="state.running || checking">
      <label for="easyTierDirect" class="form-check-label">Только прямое P2P, без передачи потока через ретранслятор</label>
    </div>
    <div class="d-flex flex-wrap gap-2">
      <button class="btn btn-primary" :disabled="busy || checking || state.running" @click="act('configure')">Создать / сохранить сеть</button>
      <button class="btn btn-outline-primary" :disabled="busy || checking || settingsChanged || !state.installed || !state.configured || state.running" @click="act('start')">Включить EasyTier</button>
      <button class="btn btn-outline-secondary" :disabled="busy || (!checking && !state.running && !state.enabled)" @click="act('stop')">{{ checking ? 'Остановить проверку' : 'Отключить' }}</button>
    </div>
    <div class="mt-3" v-if="state.configured">
      <label for="easyTierJoin" class="form-label">Прямой адрес своей ноды для клиента (необязательно)</label>
      <input id="easyTierJoin" class="form-control" v-model="joinAddress" placeholder="udp://mybeam.keenetic.link:11010" spellcheck="false">
      <div class="form-text">Оставьте пустым для использования общих узлов выше. Если используете только собственную ноду, укажите её доступный адрес.</div>
      <button class="btn btn-outline-primary mt-2" :disabled="busy || checking || settingsChanged" @click="invite">Получить приглашение</button>
      <div v-if="settingsChanged" class="form-text">Сначала сохраните изменённый список и параметры сети.</div>
    </div>
    <p class="fw-semibold mt-3 mb-1" role="status">{{ state.running ? (state.ready ? 'Адаптер готов' : 'Запускаем сеть…') : 'EasyTier отключён' }}<span v-if="state.address"> · {{ state.address }}</span></p>
    <p v-if="state.running && state.ready && !remotePeers.length" class="text-body-secondary">Ожидаем соединения с другими узлами. Готовность адаптера ещё не означает, что клиент доступен.</p>
    <p v-if="state.error" class="text-danger">Узел остановился. Проверьте установку модуля и права на создание виртуального адаптера.</p>
    <div v-if="state.running && remotePeers.length" class="table-responsive mt-2"><table class="table"><thead><tr><th>Устройство</th><th>Адрес</th><th>Маршрут</th><th>Пинг</th></tr></thead><tbody><tr v-for="peer in remotePeers" :key="peer.id"><td>{{ peer.hostname }}</td><td>{{ peer.ipv4 || 'Общий узел' }}</td><td>{{ peer.cost === 'p2p' ? 'Прямое P2P' : 'Через ретранслятор' }}</td><td>{{ peer.lat_ms }} мс</td></tr></tbody></table></div>
    <div v-if="invitation" class="mt-3">
      <label for="easyTierInvite" class="form-label">Приглашение для Windows-клиента Beam</label>
      <textarea id="easyTierInvite" class="form-control" rows="3" :value="invitation" readonly spellcheck="false"></textarea>
      <div class="d-flex flex-wrap gap-2 mt-2"><button class="btn btn-outline-primary" @click="copy">{{ copied ? 'Скопировано' : 'Копировать приглашение' }}</button><button class="btn btn-outline-secondary" @click="invitation = ''">Скрыть</button></div>
      <p class="form-text">Приглашение содержит ключ частной VPN-сети. Передавайте его своим устройствам. Оно не заменяет пароль пользователя Beam.</p>
    </div>
    <p class="small text-body-secondary mt-3 mb-0">Модуль не меняет захват, кодеки и параметры видеопотока. Сохранённое включение восстанавливается при следующем запуске сервера. Windows-клиент подключает сеть по кнопке. Android будет добавлен после проверки этого прототипа.</p>
  </section>
</template>
<script>
export default {
  data: () => ({ state: {}, settings: { peers: '', listen: 11010, direct_only: false }, joinAddress: '', busy: false, pendingAuto: false, error: '', invitation: '', copied: false, timer: null }),
  computed: {
    remotePeers() { return (this.state.peer_routes || []).filter(peer => peer.cost !== 'Local') },
    nodeCheck() { return this.state.node_check || {} },
    checking() { return !!this.nodeCheck.checking },
    settingsChanged() { const saved = this.state.settings; const list = s => s.trim().split(/\s+/).join(' '); return !!saved && (list(saved.peers) !== list(this.settings.peers) || saved.listen !== this.settings.listen || saved.direct_only !== this.settings.direct_only) }
  },
  mounted() { this.load(true); this.timer = setInterval(() => { if (!this.busy) this.load(false) }, 4000) },
  beforeUnmount() { clearInterval(this.timer) },
  methods: {
    async request(body) {
      const response = await fetch('./api/beam/easytier', { credentials: 'include', cache: 'no-store', ...(body ? { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) } : {}) });
      const result = await response.json(); if (!response.ok || !result.status) throw new Error(result.error || 'Не удалось выполнить операцию EasyTier'); return result
    },
    applyCheckedNodes() { if (!this.pendingAuto || this.checking) return; this.pendingAuto = false; if (this.nodeCheck.recommended) this.settings.peers = this.nodeCheck.recommended.split(/\s+/).join('\n') },
    async load(initial) { try { const result = await this.request(); this.state = result.easytier; if (initial) this.settings = this.state.settings ? { ...this.state.settings } : { ...this.settings, peers: this.state.node_defaults || '' }; this.applyCheckedNodes() } catch (e) { this.error = e.message } },
    async checkNodes(automatic) { this.busy = true; this.error = ''; this.pendingAuto = automatic; this.invitation = ''; try { const result = await this.request({ operation: 'nodes', peers: automatic ? '' : this.settings.peers }); this.state = result.easytier; this.applyCheckedNodes() } catch (e) { this.pendingAuto = false; this.error = e.message } finally { this.busy = false } },
    async act(operation) { this.busy = true; this.error = ''; try { const result = await this.request({ operation, ...(operation === 'configure' ? { settings: this.settings } : {}) }); this.state = result.easytier; if (operation === 'configure') this.invitation = '' } catch (e) { this.error = e.message } finally { this.busy = false } },
    async invite() { this.busy = true; this.error = ''; try { const result = await this.request({ operation: 'invite', peers: this.joinAddress }); this.invitation = 'beam-easytier:v1:' + btoa(JSON.stringify(result.invitation)).replaceAll('+', '-').replaceAll('/', '_').replace(/=+$/, '') } catch (e) { this.error = e.message } finally { this.busy = false } },
    async copy() { try { await navigator.clipboard.writeText(this.invitation); this.copied = true; setTimeout(() => { this.copied = false }, 1500) } catch { this.error = 'Выделите приглашение и скопируйте вручную' } }
  }
}
</script>
