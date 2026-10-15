<template>
  <section v-if="state.supported || !loaded || error || loadError" class="card card-body">
    <div class="d-flex flex-wrap align-items-center justify-content-between gap-2 mb-2">
      <h2 class="h4 mb-0">Beam Connect</h2><span class="badge text-bg-secondary">На основе EasyTier</span>
    </div>
    <p class="text-body-secondary">Нажмите «Создать сеть» — Beam выдаст этому компьютеру ID, проверит общие узлы и включит соединение. По ID к компьютеру можно подключиться из интернета без проброса портов.</p>
    <p v-if="!loaded" role="status">Получаем состояние сети…</p>
    <div v-if="error || loadError || setup.error" class="alert alert-danger" role="alert">{{ error || loadError || setup.error }}</div>
    <p v-if="loaded && !state.installed" class="alert alert-info mb-3">Для подключения выберите компонент «Beam Connect» в установщике Beam Server.</p>
    <p v-else-if="loaded && state.id_supported === false" class="alert alert-info mb-3">Для подключения по ID обновите модуль Beam Connect до версии 0.1.3. Существующая сеть по приглашению продолжает работать.</p>
    <div class="d-flex flex-wrap align-items-center gap-2">
      <button class="btn btn-primary" data-action="create-network" :disabled="!loaded || busy || checking || setup.busy || state.running || !state.installed || settingsChanged" @click="createNetwork">{{ primaryLabel }}</button>
      <button class="btn btn-outline-secondary" data-action="stop-network" :disabled="busy || !canStop" @click="act('stop')">{{ setup.busy || checking ? 'Отменить настройку' : 'Отключить Beam Connect' }}</button>
      <span class="ms-sm-auto fw-semibold" :class="state.ready && state.running ? 'text-success' : 'text-body-secondary'" role="status">{{ phaseText }}<span v-if="state.running && state.ready && state.address"> · {{ state.address }}</span></span>
    </div>
    <p v-if="setup.busy" class="form-text mt-2 mb-0">{{ setup.phase === 'checking' ? 'Проверяем реальные соединения. Это может занять около минуты.' : 'Создаём адаптер. Подтвердите запрос Windows, если он появится.' }}</p>
    <p v-if="settingsChanged" class="form-text mt-2 mb-0">Сохраните изменения в дополнительных настройках, затем включите сеть.</p>
    <p v-if="state.error && !setup.error" class="text-danger mt-2 mb-0">Не удалось запустить сеть. Проверьте модуль и разрешение на создание адаптера.</p>
    <div v-if="state.id" class="beam-id mt-4">
      <div class="fw-semibold mb-1">ID этого компьютера</div>
      <div class="d-flex flex-wrap align-items-center gap-3">
        <span class="beam-id-value" data-id>{{ state.id }}</span>
        <button class="btn btn-primary" data-action="copy-id" @click="copy(state.id, 'id')">{{ copied === 'id' ? 'Скопировано' : 'Скопировать ID' }}</button>
      </div>
      <p class="form-text mb-0">В клиенте Beam для Windows введите этот ID в поле «Адрес сервера», затем имя и пароль пользователя Beam. ID — адрес, а не пароль: без входа по нему ничего не видно. По ID открыт только поток Beam — веб-панель и другие службы этого компьютера недоступны, видео всегда шифруется. Войти по ID могут пользователи с паролем не короче 8 символов: проверьте отметки «не по ID» в разделе <a href="./users">«Пользователи»</a>.</p>
    </div>
    <div v-else-if="state.configured && loaded" class="alert alert-info mt-4 mb-0">
      Эта сеть работает только по приглашению. Переведите её на подключение по ID: клиенту Windows хватит ID, имени и пароля Beam.
      <div class="mt-2"><button class="btn btn-sm btn-primary" data-action="use-id" :disabled="working || state.running || !state.installed || settingsChanged" @click="changeId">Перейти на подключение по ID</button><span v-if="state.running" class="form-text ms-2">Сначала отключите сеть.</span></div>
    </div>
    <div v-if="confirmId" class="alert alert-warning mt-3 mb-0" role="alert">
      {{ state.id ? 'Все, кто знает прежний ID, и прежние приглашения перестанут подключаться.' : 'Прежние приглашения перестанут работать: Android и iPhone нужно будет подключить заново по новой ссылке.' }}
      <div class="mt-2"><button class="btn btn-sm btn-warning" data-action="confirm-id" :disabled="working" @click="changeId">Подтвердить</button><button class="btn btn-sm btn-outline-secondary ms-2" @click="confirmId = false">Отмена</button></div>
    </div>
    <div v-if="invitation" class="mt-4">
      <label for="easyTierInvite" class="form-label fw-semibold">{{ state.id ? 'Ссылка для Android и подключения без ID' : 'Ссылка для подключения клиента Beam' }}</label>
      <textarea id="easyTierInvite" class="form-control" rows="2" :value="invitation" readonly spellcheck="false"></textarea>
      <div class="d-flex flex-wrap gap-2 mt-2"><button class="btn btn-primary" data-action="copy-invitation" @click="copy(invitation, 'invitation')">{{ copied === 'invitation' ? 'Скопировано' : 'Скопировать ссылку' }}</button><button class="btn btn-outline-secondary" @click="hideInvitation">Скрыть</button></div>
      <p class="form-text mb-0">На Windows или Android вставьте её в настройках Beam «Beam Connect». Ссылка содержит ключ сети — передавайте её только своим устройствам. Далее действуют обычный вход или PIN и права пользователя.</p>
    </div>
    <button v-else-if="state.configured && !working" class="btn btn-outline-primary align-self-start mt-3" :disabled="settingsChanged" @click="invite()">Показать ссылку для клиента</button>
    <details class="mt-4 beam-internet-details">
      <summary class="fw-semibold">Moonlight, iPhone и другие клиенты</summary>
      <div class="pt-3">
        <p>Moonlight использует ту же сеть. Установите отдельное приложение EasyTier на устройстве клиента и импортируйте файл настроек ниже. На iPhone есть <a href="https://apps.apple.com/app/easytier/id6788989728" target="_blank" rel="noopener noreferrer">EasyTier для iOS 16+</a>; его доступность зависит от региона App Store.</p>
        <div class="d-flex flex-wrap gap-2 align-items-center"><button class="btn btn-outline-primary" data-action="export-client" :disabled="!state.configured || working || settingsChanged" @click="exportClient">Скачать конфигурацию EasyTier</button><button class="btn btn-outline-secondary" :disabled="!state.address" @click="copy(state.address, 'address')">{{ copied === 'address' ? 'Адрес скопирован' : 'Скопировать адрес для Moonlight' }}</button></div>
        <ol class="mt-3 mb-2"><li>Импортируйте файл TOML в EasyTier и подключите сеть.</li><li>В Moonlight добавьте компьютер вручную: <code class="text-break">{{ state.address || 'адрес появится после создания сети' }}</code>.</li><li>В Beam откройте <a href="./users#pin">«Пользователи → Сопряжение по PIN»</a>, введите PIN и выберите пользователя с нужными правами.</li></ol>
        <p class="small text-body-secondary">Первое сопряжение Moonlight на iPhone рекомендуется выполнить дома, в локальной сети. Файл содержит ключ сети, сохраняйте его в приватном месте.</p>
        <p class="small text-body-secondary mb-0">WireGuard через Keenetic тоже подходит, когда VPN-сервер доступен из интернета. Для публичного IPv4 KeenDNS должен работать в режиме «Прямой доступ». Один конфиг WireGuard не обходит CGNAT. Альтернатива для Moonlight — Tailscale или ZeroTier на сервере и клиенте. <a href="https://github.com/moonlight-stream/moonlight-docs/wiki/Setup-Guide#streaming-over-the-internet" target="_blank" rel="noopener noreferrer">Инструкция Moonlight</a></p>
      </div>
    </details>
    <details class="mt-3 beam-internet-details">
      <summary class="fw-semibold">Дополнительные настройки и диагностика</summary>
      <div class="pt-3">
        <div class="d-flex flex-wrap gap-2 mb-2"><button class="btn btn-outline-primary" :disabled="working || state.running || !state.installed || settingsChanged" @click="act('setup')">Подобрать лучшие узлы и включить сеть</button><button class="btn btn-outline-secondary" :disabled="working || state.running || !state.installed || !settings.peers.trim()" @click="checkNodes">Проверить мой список</button></div>
        <p class="form-text">Повторный подбор сохраняет ID, имя сети и ключ. Если список изменился, передайте обновлённую ссылку клиентам по приглашению. Пинг общего узла не равен задержке видеосеанса.</p>
        <div v-if="state.id" class="mb-3"><button class="btn btn-outline-danger" data-action="change-id" :disabled="working || state.running || !state.installed || settingsChanged" @click="changeId">Сменить ID</button><div class="form-text">Новый ID закрывает доступ всем, кто знал прежний. Доступно при отключённой сети.</div></div>
        <div v-if="nodeCheck.nodes?.length" class="table-responsive"><table class="table table-sm"><thead><tr><th>Узел</th><th>Соединение</th><th>Пинг узла</th></tr></thead><tbody><tr v-for="node in nodeCheck.nodes" :key="node.uri"><td class="text-break">{{ node.uri }}</td><td :class="node.reachable ? 'text-success' : 'text-body-secondary'">{{ node.reachable ? 'Доступен' : 'Не отвечает' }}</td><td>{{ node.reachable && node.latency_ms > 0 ? Math.round(node.latency_ms) + ' мс' : '—' }}</td></tr></tbody></table></div>
        <p v-if="nodeCheck.error" class="text-danger">Проверка узлов не завершилась. Проверьте интернет и установку модуля.</p>
        <div class="row g-3">
          <div class="col-lg-8"><label for="easyTierPeers" class="form-label fw-semibold">Общие узлы сервера и клиента</label><textarea id="easyTierPeers" class="form-control" rows="3" v-model="settings.peers" :disabled="state.running || working" placeholder="tcp://node.example:11010" spellcheck="false"></textarea><div class="form-text">Собственные адреса можно задать вручную. Общие узлы помогают найти устройства; пропускная способность ретранслятора зависит от его нагрузки.</div></div>
          <div class="col-lg-4"><label for="easyTierPort" class="form-label fw-semibold">Порт своей ноды (UDP)</label><input id="easyTierPort" class="form-control" type="number" min="1024" max="65535" v-model.number="settings.listen" :disabled="state.running || working"><div class="form-text">Для доступа к своей ноде по публичному IP переадресуйте этот порт на сервер.</div></div>
        </div>
        <div class="form-check form-switch my-3"><input id="easyTierDirect" class="form-check-input" type="checkbox" v-model="settings.direct_only" :disabled="state.running || working"><label for="easyTierDirect" class="form-check-label">Только прямое P2P, без передачи видео через ретранслятор</label></div>
        <button class="btn btn-outline-primary" :disabled="working || state.running" @click="act('configure')">Сохранить ручные настройки</button>
        <div class="mt-3" v-if="state.configured"><label for="easyTierJoin" class="form-label">Прямой адрес своей ноды для клиента (необязательно)</label><input id="easyTierJoin" class="form-control" v-model="joinAddress" placeholder="udp://mybeam.keenetic.link:11010" spellcheck="false" :disabled="working"><div class="form-text">Пустое поле использует сохранённые общие узлы. Для своей ноды укажите её доступный адрес.</div><button class="btn btn-outline-secondary mt-2" :disabled="working || settingsChanged" @click="invite(joinAddress)">Обновить ссылку с этим адресом</button></div>
        <div v-if="state.running && remotePeers.length" class="table-responsive mt-3"><table class="table"><thead><tr><th>Устройство</th><th>Адрес</th><th>Маршрут</th><th>Пинг</th></tr></thead><tbody><tr v-for="peer in remotePeers" :key="peer.id"><td>{{ peer.hostname }}</td><td>{{ peer.ipv4 || 'Общий узел' }}</td><td>{{ peer.cost === 'p2p' ? 'Прямое P2P' + (String(peer.tunnel_proto || '').toLowerCase().includes('udp') ? (String(peer.tunnel_proto || '').toLowerCase().includes('tcp') ? ' · UDP/TCP' : ' · UDP') : String(peer.tunnel_proto || '').toLowerCase().includes('tcp') ? ' · TCP' : '') : 'Через ретранслятор' }}</td><td>{{ peer.lat_ms }} мс</td></tr></tbody></table></div>
        <p v-if="state.external_ips && state.external_ips.length" class="small text-body-secondary mt-3 mb-0">Внешние адреса этого ПК: {{ state.external_ips.join(', ') }}. Они определены сетевой проверкой и не подтверждают доступность входящих соединений.</p>
        <p class="small text-body-secondary mt-3 mb-0">Beam автоматически устанавливает прямую связь и использует ретранслятор при необходимости, если не включено «Только прямое P2P». Готовность адаптера не подтверждает доступность клиента и качество видео. Включённая сеть восстанавливается при запуске сервера; клиенты Windows и Android подключаются по кнопке.</p>
      </div>
    </details>
  </section>
</template>
<script>
export default {
  data: () => ({ state: {}, settings: { peers: '', listen: 11010, direct_only: false }, joinAddress: '', loaded: false, loading: false, busy: false, error: '', loadError: '', invitation: '', invitationFingerprint: '', hiddenInvitation: false, copied: '', confirmId: false, timer: null, copyTimer: null }),
  computed: {
    remotePeers() { return (this.state.peer_routes || []).filter(peer => peer.cost !== 'Local') },
    nodeCheck() { return this.state.node_check || {} },
    checking() { return !!this.nodeCheck.checking },
    setup() { return this.state.setup || {} },
    working() { return this.busy || this.checking || !!this.setup.busy },
    canStop() { return this.state.running || this.state.enabled || this.checking || this.setup.busy },
    primaryLabel() { return this.setup.busy ? 'Настраиваем сеть…' : this.state.running ? 'Сеть включена' : this.state.configured ? 'Включить сеть' : 'Создать сеть' },
    phaseText() { if (this.setup.busy) return this.setup.phase === 'checking' ? 'Выбираем узлы…' : 'Включаем сеть…'; return this.state.running ? (this.state.ready ? 'Сеть включена' : 'Подключаемся…') : this.setup.phase === 'failed' ? 'Требуется повторная попытка' : 'Сеть отключена' },
    settingsChanged() { const saved = this.state.settings; const list = s => s.trim().split(/\s+/).join(' '); return !!saved && (list(saved.peers) !== list(this.settings.peers) || saved.listen !== this.settings.listen || saved.direct_only !== this.settings.direct_only) },
    fingerprint() { return JSON.stringify([this.state.settings, this.state.address, this.state.id]) }
  },
  mounted() { this.load(true); this.timer = setInterval(() => { if (!document.hidden && !this.busy && !this.loading) this.load(false) }, 2000) },
  beforeUnmount() { clearInterval(this.timer); clearTimeout(this.copyTimer) },
  methods: {
    async request(body) {
      const response = await fetch('./api/beam/easytier', { credentials: 'include', cache: 'no-store', ...(body ? { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) } : {}) });
      const result = await response.json(); if (!response.ok || !result.status) throw new Error(result.error || 'Не удалось выполнить операцию Beam Connect'); return result
    },
    async load(initial) {
      if (this.loading) return;
      this.loading = true;
      try {
        const dirty = this.settingsChanged;
        const result = await this.request(); this.state = result.easytier; this.loaded = true; this.loadError = '';
        if (initial || !dirty) this.settings = this.state.settings ? { ...this.state.settings } : { ...this.settings, peers: this.state.node_defaults || '' };
        if (this.invitationFingerprint && this.invitationFingerprint !== this.fingerprint) { this.invitation = ''; this.invitationFingerprint = ''; this.hiddenInvitation = false };
        if (this.state.configured && !this.working && !this.settingsChanged && !this.hiddenInvitation && !this.invitation && !this.error && !this.setup.error && !this.state.error) await this.invite()
      } catch (e) { this.loadError = e.message } finally { this.loading = false }
    },
    async createNetwork() { await this.act(this.state.configured ? 'start' : 'setup') },
    // A new ID replaces the network key: confirm, then pick every reachable node and start.
    async changeId() {
      if (!this.confirmId) { this.confirmId = true; return }
      this.confirmId = false; this.busy = true; this.error = ''; this.invitation = ''; this.invitationFingerprint = ''; this.hiddenInvitation = false
      try { await this.request({ operation: 'id' }) }
      catch (e) { this.error = e.message; this.busy = false; await this.load(false); return }
      this.busy = false; await this.act('setup')
    },
    async checkNodes() { this.busy = true; this.error = ''; try { const result = await this.request({ operation: 'nodes', peers: this.settings.peers }); this.state = result.easytier } catch (e) { this.error = e.message } finally { this.busy = false } },
    async act(operation) {
      this.busy = true; this.error = '';
      if (operation === 'setup' || operation === 'configure') { this.invitation = ''; this.invitationFingerprint = ''; this.hiddenInvitation = false };
      try { const result = await this.request({ operation, ...(operation === 'configure' ? { settings: this.settings } : {}) }); this.state = result.easytier; if (operation === 'configure' && this.state.settings) this.settings = { ...this.state.settings } }
      catch (e) { this.error = e.message } finally { this.busy = false };
      await this.load(false)
    },
    async invite(peers = '') { this.busy = true; this.error = ''; try { const result = await this.request({ operation: 'invite', peers }); this.invitation = 'beam-easytier:v1:' + btoa(JSON.stringify(result.invitation)).replaceAll('+', '-').replaceAll('/', '_').replace(/=+$/, ''); this.invitationFingerprint = this.fingerprint; this.hiddenInvitation = false } catch (e) { this.error = e.message } finally { this.busy = false } },
    hideInvitation() { this.invitation = ''; this.hiddenInvitation = true },
    async exportClient() {
      this.busy = true; this.error = '';
      try { const result = await this.request({ operation: 'export', peers: this.joinAddress }); const url = URL.createObjectURL(new Blob([result.configuration], { type: 'application/toml;charset=utf-8' })); const link = document.createElement('a'); link.href = url; link.download = 'Beam-Connect-client.toml'; document.body.appendChild(link); link.click(); link.remove(); setTimeout(() => URL.revokeObjectURL(url), 1000) }
      catch (e) { this.error = e.message } finally { this.busy = false }
    },
    async copy(value, kind) { try { await navigator.clipboard.writeText(value); this.copied = kind; clearTimeout(this.copyTimer); this.copyTimer = setTimeout(() => { this.copied = '' }, 1500) } catch { this.error = 'Выделите ссылку или адрес и скопируйте вручную' } }
  }
}
</script>
<style scoped>
.beam-internet-details{border-top:1px solid var(--bs-border-color);padding-top:1rem}
.beam-id-value{font-size:1.9rem;font-weight:700;letter-spacing:.06em;font-variant-numeric:tabular-nums;user-select:all}
.beam-internet-details summary{cursor:pointer;color:var(--bs-body-color);padding-block:.25rem}
.beam-internet-details summary:focus-visible{outline:2px solid var(--bs-primary);outline-offset:4px;border-radius:4px}
</style>
