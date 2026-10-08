<template>
  <section class="card card-body" aria-labelledby="notificationTitle">
    <h2 id="notificationTitle" class="h4">Уведомления о сеансах</h2>
    <p class="text-body-secondary">Показываются на компьютере с сервером. У пользователей Beam приоритет имеет тихий режим: если он включён, уведомлений нет; если выключен, уведомления приходят независимо от общих переключателей ниже. Это правило действует и для PIN-устройств, привязанных к пользователю.</p>
    <h3 class="h5">Общие настройки для устройств без пользователя Beam</h3>
    <div v-if="error" class="alert alert-danger" role="alert">{{ error }}</div>
    <div v-if="saved" class="alert alert-success" role="status">Настройки уведомлений сохранены.</div>
    <form @submit.prevent="save">
      <h3 class="h6">События</h3>
      <div class="form-check form-switch mb-2"><input id="notifyConnected" v-model="settings.connected" type="checkbox" class="form-check-input" :disabled="loading">
        <label for="notifyConnected" class="form-check-label">Подключение к сеансу</label></div>
      <div class="form-check form-switch mb-4"><input id="notifyDisconnected" v-model="settings.disconnected" type="checkbox" class="form-check-input" :disabled="loading">
        <label for="notifyDisconnected" class="form-check-label">Отключение от сеанса</label></div>
      <h3 class="h6">Клиенты</h3>
      <div class="form-check form-switch mb-2"><input id="notifyBeam" v-model="settings.beam" type="checkbox" class="form-check-input" :disabled="loading">
        <label for="notifyBeam" class="form-check-label">Другие устройства Beam без привязки к пользователю</label></div>
      <div class="form-check form-switch mb-4"><input id="notifyPin" v-model="settings.moonlight" type="checkbox" class="form-check-input" :disabled="loading">
        <label for="notifyPin" class="form-check-label">PIN-устройства без привязки к пользователю</label></div>
      <button class="btn btn-primary" :disabled="loading || busy">Сохранить</button>
    </form>
  </section>
</template>
<script setup>
import { ref, reactive, onMounted } from 'vue'
const settings = reactive({ beam: true, moonlight: true, connected: true, disconnected: true })
const error = ref(''), saved = ref(false), loading = ref(true), busy = ref(false)
async function request(body) {
  const r = await fetch('./api/beam/notifications', {
    credentials: 'include', headers: { 'Content-Type': 'application/json' },
    ...(body ? { method: 'POST', body: JSON.stringify(body) } : {})
  })
  const result = await r.json()
  if (!r.ok || !result.status) throw new Error(result.error || 'Не удалось загрузить или сохранить настройки')
  return result
}
onMounted(async () => {
  try { Object.assign(settings, (await request()).notifications) }
  catch (e) { error.value = e.message }
  finally { loading.value = false }
})
async function save() {
  error.value = ''; saved.value = false; busy.value = true
  try { await request(settings); saved.value = true }
  catch (e) { error.value = e.message }
  finally { busy.value = false }
}
</script>
