<script setup>
import { computed, onMounted, onUnmounted, ref } from 'vue'

const props = defineProps({ dirty: Boolean })
const state = ref(null)
const busy = ref(false)
const message = ref('')
const error = ref(false)
const test = computed(() => state.value?.last_test)
const gpuNames = computed(() => [...new Set(state.value?.hardware.gpus.map(gpu => gpu.name) ?? [])])
const labels = {
  nvenc: 'NVIDIA NVENC',
  quicksync: 'Intel Quick Sync',
  amdvce: 'AMD AMF',
  software: 'CPU',
}
let closed = false
onUnmounted(() => { closed = true })

async function request(path = '', method = 'GET') {
  const response = await fetch('./api/beam/auto-tune' + path, {
    method, cache: 'no-store', credentials: 'same-origin',
    ...(method === 'POST' ? { headers: { 'Content-Type': 'application/json' }, body: '{}' } : {}),
  })
  if (response.status === 401) {
    if (!closed) location.assign('./login?redir=./config#auto-tune')
    throw new Error('Войдите в веб-панель, чтобы увидеть результат проверки.')
  }
  if (!response.ok) throw new Error('Веб-панель сервера недоступна.')
  return response.json()
}

async function load() {
  const result = await request()
  if (!result.auto_config) throw new Error('Автонастройка недоступна в этой сборке сервера.')
  if (!closed) state.value = result.auto_config
  return result.auto_config
}

onMounted(() => load().catch(e => {
  error.value = true
  message.value = e.message
}))

async function run() {
  busy.value = true
  error.value = false
  message.value = 'Проверяем железо и кодируем тестовые кадры…'
  try {
    const result = await request('', 'POST')
    if (!result.status || result.state !== 'pending') {
      error.value = true
      message.value = result.message
      await load()
      return
    }
    message.value = 'Проверка пройдена. Перезапускаем Beam Server…'
    try {
      const restart = await request('/restart', 'POST')
      if (!restart.status) {
        message.value = restart.message
        error.value = true
        await load()
        return
      }
    } catch { /* The restart can close the HTTP connection before the reply arrives. */ }
    for (let attempt = 0; attempt < 30 && !closed; attempt++) {
      await new Promise(resolve => setTimeout(resolve, 1000))
      try {
        const updated = await load()
        if (['applied', 'rolled_back'].includes(updated.last_test?.state)) {
          error.value = updated.last_test.state === 'rolled_back'
          message.value = updated.last_test.message
          return
        }
      } catch { /* Wait for the local web server to come back. */ }
    }
    if (!closed) message.value = 'Профиль подготовлен. Результат появится после запуска сервера.'
  } catch (e) {
    error.value = true
    message.value = e.message
  } finally {
    busy.value = false
  }
}
</script>

<template>
  <div class="config-page">
    <section class="card card-body mb-4" aria-labelledby="beam-auto-config-title">
      <div class="d-flex flex-wrap justify-content-between align-items-start gap-3 mb-3">
        <div>
          <h2 id="beam-auto-config-title" class="h5 mb-1">Автонастройка</h2>
          <p class="text-body-secondary mb-0">Beam Server проверит кодирование и подберёт настройки для новых сеансов.</p>
        </div>
        <button class="btn btn-primary" @click="run" :disabled="busy || !state || dirty || state.running || state.streams > 0">
          <span v-if="busy" class="spinner-border spinner-border-sm me-2" aria-hidden="true"></span>
          Автонастройка
        </button>
      </div>
      <p class="small mb-3" v-if="dirty">Сохраните ручные изменения перед запуском.</p>
      <p class="small mb-3" v-else-if="state?.streams > 0">Завершите активные сеансы, чтобы начать проверку.</p>
      <p v-else class="small text-body-secondary mb-3">Если проверка пройдёт, сервер перезапустится и применит профиль.</p>
      <p v-if="message || test?.message" role="status" aria-live="polite" :class="{ 'text-danger': error || (!message && test?.state === 'rolled_back') }">
        {{ message || test.message }}
      </p>
      <dl v-if="state" class="row mb-0">
        <dt class="col-sm-4">Процессор</dt>
        <dd class="col-sm-8">{{ state.hardware.physical_cores || '—' }} ядер · {{ state.hardware.logical_processors }} потоков</dd>
        <dt class="col-sm-4">Видеокарты</dt>
        <dd class="col-sm-8">
          <div v-for="name in gpuNames" :key="name">{{ name }}</div>
          <span v-if="!gpuNames.length">Видеоадаптеры не обнаружены</span>
        </dd>
        <dt class="col-sm-4">Экраны</dt>
        <dd class="col-sm-8">
          <div v-for="(display, i) in state.hardware.displays" :key="i">
            {{ display.name }} · {{ display.width }} × {{ display.height }} · {{ display.refresh_hz || '—' }} Гц
          </div>
          <span v-if="!state.hardware.displays.length">Активных экранов нет</span>
        </dd>
        <dt class="col-sm-4">Энкодер и доступные кодеки</dt>
        <dd class="col-sm-8 mb-0">{{ labels[state.active_encoder] || 'Ожидает проверки' }}<template v-if="state.active_codecs.length"> · {{ state.active_codecs.join(' · ') }}</template></dd>
        <template v-if="state.negotiated_codecs?.length">
          <dt class="col-sm-4">Кодеки активных сеансов</dt>
          <dd class="col-sm-8 mb-0">{{ state.negotiated_codecs.map(item => item.codec + ' × ' + item.streams).join(' · ') }}</dd>
        </template>
      </dl>
    </section>
    <section v-if="test" class="card card-body" aria-labelledby="beam-auto-results-title">
      <h2 id="beam-auto-results-title" class="h6">Последняя проверка</h2>
      <p v-if="test.profile" class="mb-2">
        {{ labels[test.profile.encoder] }} · предпочтительный {{ test.profile.preferred_codec }} · до {{ test.profile.bitrate_kbps / 1000 }} Мбит/с
      </p>
      <div v-if="test.tests?.length" class="table-responsive">
        <table class="table table-sm mb-0">
          <thead><tr><th>Энкодер</th><th>Кодек</th><th>Кадры</th><th>Макс., мс</th><th>Результат</th></tr></thead>
          <tbody>
            <tr v-for="item in test.tests" :key="item.encoder + ':' + item.codec">
              <td>{{ labels[item.encoder] }}</td><td>{{ item.codec }}</td><td>{{ item.frames }}</td>
              <td>{{ item.worst_us == null ? '—' : (item.worst_us / 1000).toFixed(2) }}</td>
              <td>{{ item.passed ? 'Пройдено' : 'Недоступен' }}</td>
            </tr>
          </tbody>
        </table>
      </div>
    </section>
  </div>
</template>
