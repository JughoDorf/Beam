<template>
  <section aria-labelledby="pairingTitle">
    <div class="card card-body mb-4">
      <div class="d-flex flex-wrap gap-3 align-items-center justify-content-between">
        <div><h2 id="pairingTitle" class="h4 mb-1">Клиенты Moonlight</h2><p class="text-body-secondary mb-0">Сопряжение по PIN с правами выбранного пользователя Beam.</p></div>
        <div class="form-check form-switch"><input id="moonlightEnabled" class="form-check-input" type="checkbox" :checked="state.enabled" :disabled="busy || loading" @change="toggle($event.target.checked)"><label class="form-check-label" for="moonlightEnabled">Разрешить Moonlight</label></div>
      </div>
      <p class="form-text mb-0 mt-3">Отключение завершает сеансы Moonlight и запрещает новые подключения. Сопряжённые устройства сохраняются.</p>
    </div>
    <div v-if="error" class="alert alert-danger" role="alert">{{ error }}</div>
    <div v-if="message" class="alert alert-success" role="status">{{ message }}</div>
    <div class="alert alert-info"><strong>Подключение через VPN и интернет.</strong>
      <span v-if="state.compatibility_listening && state.compatibility_port === 47989"> В Moonlight можно добавить IP компьютера без порта.</span>
      <span v-else> Добавьте адрес с портом: <code>192.168.1.10:{{ state.port }}</code>.</span>
      Если сервер не найден, используйте <code>IP:{{ state.port }}</code>. Между домами нужен маршрут к компьютеру через VPN и доступ к портам сервера. Автоматический поиск через mDNS обычно не проходит через маршрутизируемый VPN.
    </div>
    <div v-if="state.compatibility_error" class="alert alert-warning">Стандартный порт Moonlight {{ state.compatibility_port }} недоступен. Возможно, его занимает другая программа. Добавьте сервер как <code>IP:{{ state.port }}</code>.</div>
    <div v-if="state.enabled && !state.pairing_allowed" class="alert alert-warning">Сопряжение отключено в общих настройках сервера. Уже сопряжённые устройства могут подключаться.</div>
    <div class="d-flex flex-wrap gap-2 align-items-center justify-content-between mb-3"><h3 class="h5 mb-0">Ожидают PIN <span class="badge text-bg-secondary">{{ state.requests.length }}</span></h3><button class="btn btn-outline-secondary btn-sm" :disabled="busy" @click="refresh">Обновить</button></div>
    <p v-if="!state.requests.length" class="card card-body text-body-secondary">{{ state.enabled ? 'Выберите сервер в Moonlight. Здесь появится запрос на сопряжение.' : 'Включите Moonlight, чтобы разрешить подключения по PIN.' }}</p>
    <div v-if="!enabledUsers.length && state.enabled" class="alert alert-warning">Для сопряжения <a href="./users#accounts">создайте или включите пользователя Beam</a>.</div>
    <form v-for="pending in state.requests" :key="pending.id" class="card card-body mb-3" @submit.prevent="pair(pending)">
      <div class="d-flex flex-wrap justify-content-between gap-2 mb-3"><div><b>{{ pending.name || 'Устройство Moonlight' }}</b><div class="text-body-secondary small">{{ pending.address }} · осталось {{ Math.ceil(pending.seconds_left / 60) }} мин.</div><div class="text-body-secondary small text-break">{{ deviceDescription(pending) }}</div></div><button type="button" class="btn btn-outline-danger btn-sm" :disabled="busy" @click="reject(pending)">Отклонить</button></div>
      <div class="row g-3">
        <div class="col-sm-4"><label :for="'pin-' + pending.id" class="form-label">PIN из Moonlight</label><input :id="'pin-' + pending.id" v-model="drafts[pending.id].pin" class="form-control" inputmode="numeric" pattern="[0-9]{4}" minlength="4" maxlength="4" autocomplete="off" placeholder="1234" required></div>
        <div class="col-sm-8"><label :for="'user-' + pending.id" class="form-label">Пользователь Beam</label><select :id="'user-' + pending.id" v-model="drafts[pending.id].user" class="form-select" required><option value="" disabled>Выберите пользователя и его права</option><option v-for="user in enabledUsers" :key="user.name" :value="user.name">{{ user.name }} — {{ rights(user) }}</option></select></div>
        <div class="col-sm-8"><label :for="'device-' + pending.id" class="form-label">Имя устройства</label><input :id="'device-' + pending.id" v-model="drafts[pending.id].name" class="form-control" maxlength="128" placeholder="Например, ноутбук"></div>
        <div class="col-sm-4 d-flex align-items-end"><button class="btn btn-primary w-100" :disabled="busy || !enabledUsers.length">Сопрячь устройство</button></div>
      </div>
      <p class="form-text mb-0 mt-3">{{ accountDescription(drafts[pending.id].user) }}</p>
    </form>
    <h3 class="h5 mt-4 mb-3">Сопряжённые устройства</h3>
    <p v-if="!clients.length" class="card card-body text-body-secondary">Пока нет устройств, сопряжённых по PIN.</p>
    <form v-for="client in clients" :key="client.uuid" class="card card-body mb-3" @submit.prevent="save(client)">
      <div class="d-flex flex-wrap gap-2 justify-content-between align-items-center mb-3"><b>{{ client.name || 'Без имени' }}</b><span class="badge" :class="client.connected ? 'text-bg-success' : 'text-bg-secondary'">{{ client.connected ? 'Подключён' : 'Не подключён' }}</span></div>
      <p v-if="client.device?.id" class="small text-body-secondary text-break mb-3">{{ deviceDescription(client) }} · Адрес при сопряжении: {{ client.device.address }}</p>
      <div class="row g-3 mb-3"><div class="col-md-5"><label :for="'name-' + client.uuid" class="form-label">Имя устройства</label><input :id="'name-' + client.uuid" v-model="client.editName" class="form-control" maxlength="128"></div>
        <div class="col-md-7"><label :for="'account-' + client.uuid" class="form-label">Пользователь и права</label><select :id="'account-' + client.uuid" v-model="client.editUser" class="form-select" required><option value="" disabled>Не назначен — выберите пользователя</option><option v-for="user in enabledUsers" :key="user.name" :value="user.name">{{ user.name }} — {{ rights(user) }}</option></select></div></div>
      <p class="form-text">{{ accountDescription(client.editUser) }}</p>
      <div class="d-flex flex-wrap gap-2"><button class="btn btn-primary btn-sm" :disabled="busy">Сохранить</button><button v-if="client.connected" type="button" class="btn btn-outline-secondary btn-sm" :disabled="busy" @click="action(client, 'disconnect')">Отключить</button><button type="button" class="btn btn-outline-danger btn-sm" :disabled="busy" @click="unpair(client)">Удалить сопряжение</button></div>
    </form>
  </section>
</template>
<script setup>
import { computed, onMounted, onUnmounted, reactive, ref } from 'vue'
const state = reactive({ enabled: true, pairing_allowed: true, port: 49000, compatibility_port: 47989, compatibility_listening: false, compatibility_error: '', requests: [] })
const drafts = reactive({}), users = ref([]), clients = ref([]), error = ref(''), message = ref(''), busy = ref(false), loading = ref(true)
const enabledUsers = computed(() => users.value.filter(user => user.enabled))
let timer, polling = false, disposed = false, ticks = 0
async function request(path, data, method = 'POST') {
  const response = await fetch('./api/' + path, { credentials: 'include', method: data === undefined ? 'GET' : method, headers: { 'Content-Type': 'application/json' }, body: data === undefined ? undefined : JSON.stringify(data) })
  const result = await response.json()
  if (!response.ok || result.status === false) throw new Error(result.error || 'Не удалось выполнить действие')
  return result
}
function applyStatus(result) {
  for (const pending of result.requests) {
    const name = pending.name || '', draft = drafts[pending.id]
    if (!draft) drafts[pending.id] = { pin: '', user: '', name, autoName: name }
    else {
      if (draft.name === draft.autoName) draft.name = name
      draft.autoName = name
    }
  }
  const ids = new Set(result.requests.map(item => item.id))
  for (const id of Object.keys(drafts)) if (!ids.has(id)) delete drafts[id]
  Object.assign(state, result)
}
async function load() {
  const [status, accounts, devices] = await Promise.all([request('beam/moonlight'), request('beam/users'), request('clients/list')])
  if (disposed) return
  applyStatus(status); users.value = accounts.users
  const edits = new Map(clients.value.map(client => [client.uuid, client]))
  clients.value = (devices.named_certs || []).filter(client => client.moonlight || !client.beam_user).map(client => ({ ...client, editName: edits.get(client.uuid)?.editName ?? client.name, editUser: edits.get(client.uuid)?.editUser ?? client.beam_user ?? '' }))
}
async function refresh() { try { await load() } catch (e) { error.value = e.message } }
async function run(operation, text) {
  if (busy.value) return
  busy.value = true; error.value = ''; message.value = ''
  try { await operation(); message.value = text; clients.value = []; await load() } catch (e) { error.value = e.message }
  finally { busy.value = false }
}
function deviceDescription(item) {
  const device = item.device || {}, parts = []
  if (device.reported_name) parts.push('Имя от Moonlight: ' + device.reported_name)
  else if (device.network_name) parts.push('Сетевое имя: ' + device.network_name)
  else parts.push(item.lookup_pending ? 'Определяем сетевое имя…' : 'Moonlight не передал имя; можно указать его вручную')
  if (device.id) parts.push('ID: ' + device.id.slice(0, 12))
  return parts.join(' · ')
}
function rights(user) { return [user.control ? 'Клавиатура и мышь' : '', (user.gamepad ?? user.control) ? 'Геймпад' : ''].filter(Boolean).join(' · ') || 'Только просмотр' }
function accountDescription(name) {
  const user = users.value.find(item => item.name === name)
  if (!user) return 'Устройство получит права выбранного пользователя. Их последующие изменения применяются автоматически.'
  const screens = user.displays?.length ? 'Доступ только к разрешённым экранам.' : 'Доступ ко всем физическим экранам.'
  return rights(user) + '. ' + screens + (user.control ? ' Доступен виртуальный экран.' : ' Клавиатура, мышь и общий буфер обмена отключены.')
}
async function toggle(enabled) { await run(() => request('beam/moonlight', { enabled }), enabled ? 'Moonlight включён.' : 'Moonlight отключён.') }
async function pair(pending) { const draft = drafts[pending.id]; await run(() => request('beam/moonlight/pin', { pairing_id: pending.id, pin: draft.pin, user: draft.user, name: draft.name.trim() }), 'PIN отправлен. Дождитесь подтверждения сопряжения в Moonlight.') }
async function reject(pending) { await run(() => request('beam/moonlight/pin', { pairing_id: pending.id }, 'DELETE'), 'Запрос отклонён.') }
async function save(client) { await run(() => request('beam/moonlight/client', { uuid: client.uuid, user: client.editUser, name: client.editName.trim() }), 'Пользователь назначен. Активный сеанс завершён; подключитесь с новыми правами.') }
async function action(client, type) { await run(() => request('clients/' + type, { uuid: client.uuid }), 'Действие выполнено.') }
async function unpair(client) { if (confirm('Удалить сопряжение с устройством «' + (client.name || 'Без имени') + '»?')) await action(client, 'unpair') }
async function poll() {
  if (polling || busy.value || disposed || document.hidden) return
  polling = true
  try { if (++ticks % 4 === 0) await load(); else { const result = await request('beam/moonlight'); if (!disposed) applyStatus(result) } }
  catch (e) { if (!disposed) error.value = e.message }
  finally { polling = false }
}
onMounted(async () => { try { await load() } catch (e) { error.value = e.message } finally { loading.value = false }; if (!disposed) timer = setInterval(poll, 3000) })
onUnmounted(() => { disposed = true; clearInterval(timer) })
</script>
