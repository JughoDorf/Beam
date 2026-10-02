<template>
  <section aria-labelledby="pairingTitle">
    <h2 id="pairingTitle" class="h4">Подключение по PIN</h2>
    <p class="text-body-secondary">Для клиентов Moonlight. В клиенте выберите этот сервер, затем введите здесь показанный четырёхзначный PIN. Клиент Beam входит по имени и паролю пользователя.</p>
    <div class="alert alert-info">
      <strong>Если сервер не появился в Moonlight:</strong> добавьте IP компьютера
      с портом <code>{{ streamPort }}</code>, например <code>192.168.1.10:{{ streamPort }}</code>.
      Это порт подключения, а не порт веб-панели. В локальной сети включите mDNS
      и разрешите доступ к серверу в брандмауэре. WireGuard и Tailscale обычно
      требуют добавления по IP: автоматический поиск через multicast не проходит
      через обычный маршрутизируемый VPN. Сначала найдите сервер, затем вводите PIN.
    </div>
    <div v-if="error" class="alert alert-danger" role="alert">{{ error }}</div>
    <div v-if="message" class="alert alert-success" role="status">{{ message }}</div>
    <form class="card card-body mb-4" @submit.prevent="pair">
      <div class="row g-3 align-items-end">
        <div class="col-sm-3">
          <label for="pairPin" class="form-label">PIN из клиента</label>
          <input id="pairPin" v-model="pin" class="form-control" inputmode="numeric" pattern="[0-9]{4}"
                 minlength="4" maxlength="4" autocomplete="off" placeholder="1234" required>
        </div>
        <div class="col-sm-6">
          <label for="pairName" class="form-label">Имя устройства</label>
          <input id="pairName" v-model="name" class="form-control" maxlength="128" placeholder="Например, ноутбук">
        </div>
        <div class="col-sm-3"><button class="btn btn-primary w-100" :disabled="busy">Сопрячь устройство</button></div>
      </div>
    </form>
    <div class="d-flex justify-content-between align-items-center mb-3">
      <h3 class="h5 mb-0">Устройства с PIN</h3>
      <button class="btn btn-outline-secondary btn-sm" :disabled="busy" @click="load">Обновить</button>
    </div>
    <p class="text-body-secondary">После сопряжения задайте права устройства. «Только просмотр» закрывает ввод и общий буфер обмена. Права устройств, вошедших по паролю Beam, задаются в учётных записях.</p>
    <div v-if="loading" class="text-body-secondary" role="status">Загрузка устройств…</div>
    <p v-else-if="!clients.length" class="card card-body text-body-secondary">Пока нет устройств, сопряжённых по PIN.</p>
    <div v-for="client in clients" :key="client.uuid" class="card card-body mb-3">
      <div class="d-flex flex-wrap gap-2 justify-content-between align-items-center mb-3">
        <b>{{ client.name || 'Без имени' }}</b>
        <span class="badge" :class="client.connected ? 'text-bg-success' : 'text-bg-secondary'">{{ client.connected ? 'Подключён' : 'Не подключён' }}</span>
      </div>
      <form @submit.prevent="save(client)">
        <div class="row g-3 mb-3">
          <div class="col-md-6"><label :for="'name-' + client.uuid" class="form-label">Имя</label>
            <input :id="'name-' + client.uuid" v-model="client.editName" class="form-control" maxlength="128"></div>
          <div class="col-md-6"><label :for="'rights-' + client.uuid" class="form-label">Права</label>
            <select :id="'rights-' + client.uuid" v-model="client.control" class="form-select">
              <option :value="false">Только просмотр</option><option :value="true">Управление и буфер обмена</option>
            </select></div>
        </div>
        <div class="d-flex flex-wrap gap-2">
          <button class="btn btn-primary btn-sm" :disabled="busy">Сохранить права</button>
          <button v-if="client.connected" type="button" class="btn btn-outline-warning btn-sm" :disabled="busy" @click="action(client, 'disconnect')">Отключить сеанс</button>
          <button type="button" class="btn btn-outline-danger btn-sm" :disabled="busy" @click="unpair(client)">Удалить сопряжение</button>
        </div>
      </form>
    </div>
  </section>
</template>
<script setup>
import { ref, onMounted } from 'vue'
const pin = ref(''), name = ref(''), error = ref(''), message = ref('')
const clients = ref([]), loading = ref(false), busy = ref(false)
const streamPort = ref(49000)
const VIEW = 0x07000000, INPUT = 0x00001f00, CLIPBOARD = 0x00030000
async function request(path, body) {
  const response = await fetch('./api/' + path, {
    credentials: 'include', headers: { 'Content-Type': 'application/json' },
    ...(body === undefined ? {} : { method: 'POST', body: JSON.stringify(body) })
  })
  if (!response.ok) throw new Error('Сервер не выполнил запрос. Проверьте вход в панель.')
  const result = await response.json()
  if (!result.status) throw new Error(result.error || result.message || 'Не удалось выполнить действие')
  return result
}
async function load() {
  loading.value = true
  try {
    const result = await request('clients/list')
    clients.value = (result.named_certs || []).filter(client => !client.beam_user).map(client => ({
      ...client, editName: client.name || '', control: !!(Number(client.perm) & INPUT)
    }))
  } catch (e) { error.value = e.message } finally { loading.value = false }
}
async function run(task, success) {
  if (busy.value) return
  busy.value = true; error.value = ''; message.value = ''
  try { await task(); message.value = success; await load() }
  catch (e) { error.value = e.message }
  finally { busy.value = false }
}
async function pair() {
  await run(async () => {
    await request('pin', { pin: pin.value, name: name.value.trim() })
    pin.value = ''; name.value = ''
  }, 'Устройство сопряжено. Теперь задайте его права ниже.')
}
async function save(client) {
  await run(() => request('clients/update', {
    uuid: client.uuid, name: client.editName.trim(), perm: VIEW | (client.control ? INPUT | CLIPBOARD : 0),
    display_mode: client.display_mode || '', do: client.do || [], undo: client.undo || [],
    enable_legacy_ordering: client.enable_legacy_ordering ?? true,
    allow_client_commands: client.allow_client_commands ?? false,
    always_use_virtual_display: client.always_use_virtual_display ?? false
  }), 'Права устройства сохранены.')
}
async function action(client, type) {
  await run(() => request('clients/' + type, { uuid: client.uuid }), 'Действие выполнено.')
}
async function unpair(client) {
  if (confirm('Удалить сопряжение с устройством «' + (client.name || 'Без имени') + '»?')) await action(client, 'unpair')
}
onMounted(async () => {
  try {
    const response = await fetch('./api/config', { credentials: 'include' })
    if (response.ok) {
      const config = await response.json()
      const port = Number(config.port)
      if (Number.isInteger(port) && port > 0 && port <= 65535) streamPort.value = port
    }
  } catch (_) { /* Keep the documented default if config is unavailable. */ }
  await load()
})
</script>
