<script setup>
import {computed, onMounted, onUnmounted, ref} from 'vue'
const props = defineProps(['config'])
const available = ref(false)
const loaded = ref(false)
const applications = ref([])
const audible = ref([])
const error = ref('')
const devices = ref([])
const selectedDevice = ref(props.config.beam_audio_capture_device || '')
const routeStatus = ref(null)
const busy = ref(false)
const mode = computed(() => props.config.beam_audio_exclude_mode || 'native')
const deviceMode = computed(() => mode.value === 'devices')
const controller = new AbortController()
// Same rule as the server (src/beam/audio_exclusion.h): one EXE file name, no path or config characters.
const valid = computed(() => {
  const name = props.config.beam_audio_exclude_app || ''
  return name === '' || (name.length > 4 && name.length <= 128 && name.toLowerCase().endsWith('.exe') &&
    !/[\u0000-\u001f\u007f\/\\:;="<>|*?#]/.test(name) && name.trim() === name)
})
const excluded = computed(() => (props.config.beam_audio_exclude_app || '').toLowerCase())
async function refresh() {
  if (busy.value) return
  busy.value = true
  error.value = ''
  routeStatus.value = null
  try {
    const app = props.config.beam_audio_exclude_app || '', device = selectedDevice.value
    const query = new URLSearchParams({app, device})
    const response = await fetch('./api/audio-applications?' + query, {credentials: 'include', signal: controller.signal})
    if (!response.ok) throw new Error('Не удалось получить список приложений. Проверьте вход в веб-панель.')
    const result = await response.json()
    available.value = result.supported === true
    applications.value = result.applications || []
    audible.value = result.audio || []
    devices.value = result.devices || []
    routeStatus.value = (props.config.beam_audio_exclude_app || '') === app && selectedDevice.value === device ? result.route_status : null
    loaded.value = true
  } catch (e) { if (e.name !== 'AbortError') error.value = e.message }
  finally { busy.value = false }
}
function choose(name) { props.config.beam_audio_exclude_app = name; routeStatus.value = null }
function useDevice() {
  if (!devices.value.some(d => d.id === selectedDevice.value)) return
  props.config.beam_audio_capture_device = selectedDevice.value
  props.config.audio_sink = selectedDevice.value
  props.config.virtual_sink = selectedDevice.value
  props.config.keep_sink_default = 'enabled'
  props.config.auto_capture_sink = 'enabled'
  routeStatus.value = null
}
onMounted(refresh)
onUnmounted(() => controller.abort())
</script>

<template>
  <section class="card p-3 mb-3">
    <h3 class="h5">Исключение звука приложения</h3>
    <p class="form-text mt-0">Оставьте звук игры в трансляции, а Beam или голосовой чат исключите, чтобы убрать эхо при встречных сеансах.</p>
    <label for="beam_audio_exclude_mode" class="form-label">Способ исключения</label>
    <select id="beam_audio_exclude_mode" class="form-select mb-3" :value="mode"
      @change="props.config.beam_audio_exclude_mode = $event.target.value; routeStatus = null">
      <option value="native" :disabled="loaded && !available">Без драйвера — Windows 10 2004+ / 11</option>
      <option value="devices">Раздельные аудиоустройства — Windows 10 / 11</option>
    </select>
    <label for="beam_audio_exclude_app" class="form-label">Не передавать звук</label>
    <div class="d-flex flex-wrap gap-2">
      <input id="beam_audio_exclude_app" class="form-control flex-grow-1" style="min-width: 180px; width: auto"
        list="beam-audio-apps" v-model="props.config.beam_audio_exclude_app" :disabled="!available && !deviceMode"
        @input="routeStatus = null"
        :class="{'is-invalid': !valid}" maxlength="128" placeholder="Без исключений — оставьте пустым" />
      <datalist id="beam-audio-apps">
        <option value="Beam.exe">Beam</option><option value="Discord.exe">Discord</option>
        <option value="Telegram.exe">Telegram</option>
        <option v-for="app in applications" :key="app" :value="app" />
      </datalist>
      <button type="button" class="btn btn-outline-secondary" :disabled="busy" @click="refresh">{{ busy ? 'Проверка…' : 'Обновить и проверить' }}</button>
      <button type="button" class="btn btn-outline-secondary" :disabled="!props.config.beam_audio_exclude_app" @click="choose('')">Выключить</button>
    </div>
    <p v-if="!valid" class="text-danger mt-2 mb-0">Укажите только имя файла программы, например Discord.exe — без пути и символов / \ : ; = # " &lt; &gt; | * ?</p>
    <div v-if="available || deviceMode" class="d-flex flex-wrap gap-2 mt-2 align-items-center">
      <span class="form-text m-0">Быстрый выбор:</span>
      <button type="button" class="btn btn-sm" :class="excluded === 'beam.exe' ? 'btn-primary' : 'btn-outline-primary'"
        @click="choose('Beam.exe')">Beam — встречные сеансы</button>
      <button v-for="app in audible.filter(a => a.toLowerCase() !== 'beam.exe')" :key="'audio-' + app" type="button"
        class="btn btn-sm" :class="excluded === app.toLowerCase() ? 'btn-primary' : 'btn-outline-secondary'"
        :title="'Сейчас воспроизводит звук'" @click="choose(app)">♪ {{ app }}</button>
    </div>
    <div v-if="deviceMode" class="mt-3">
      <label for="beam_audio_capture_device" class="form-label">Отдельное устройство для трансляции</label>
      <div class="d-flex flex-wrap gap-2">
        <select id="beam_audio_capture_device" class="form-select" style="flex: 1 1 240px; min-width: 0"
          v-model="selectedDevice" @change="routeStatus = null">
          <option value="">Выберите виртуальное устройство</option>
          <option v-for="d in devices" :key="d.id" :value="d.id">{{ d.name }}</option>
        </select>
        <button type="button" class="btn btn-outline-primary" :disabled="!selectedDevice" @click="useDevice">Использовать устройство</button>
      </div>
      <ol class="form-text mt-3 mb-2 ps-3">
        <li>Установите виртуальное устройство, например <a href="https://vb-audio.com/Cable/" target="_blank" rel="noopener noreferrer">VB-CABLE</a>, либо используйте уже установленный Steam Streaming Speakers. Драйвер устанавливается отдельно; Beam его не скачивает. После установки обновите список.</li>
        <li>Выберите CABLE Input или Steam Streaming Speakers выше и нажмите «Использовать устройство». Сохраните настройки и перезапустите сервер.</li>
        <li>На серверном ПК откройте Windows → Система → Звук → Параметры устройств и громкости приложений. Для исключаемой программы явно выберите обычные наушники или колонки. Для игры оставьте выход «По умолчанию». Программа появляется в микшере после воспроизведения звука; иногда её нужно перезапустить.</li>
        <li>Во время сеанса Beam использует отдельное устройство для игры, а исключаемая программа продолжает звучать в наушниках. Выйдите из встречных сеансов перед первой настройкой. При необходимости повторите настройку на втором ПК.</li>
      </ol>
      <p class="form-text mb-1">Этот режим сохраняет звук игры без приглушения, но требует раздельной маршрутизации в Windows. Не включайте «Прослушивать с данного устройства» обратно в устройство трансляции. Локальное прослушивание игры через виртуальное устройство настраивается отдельно.</p>
      <p v-if="routeStatus === 0" class="text-success mb-1" role="status">На момент проверки приложение не найдено на устройстве трансляции. Проверьте ещё раз, когда оно воспроизводит звук.</p>
      <p v-else-if="routeStatus === 1" class="form-text mb-1" role="status">Сейчас в Windows выбрано другое устройство. Повторите проверку во время сеанса после применения настроек.</p>
      <p v-else-if="routeStatus === 2" class="text-danger mb-1" role="status">Приложение использует устройство трансляции. Назначьте ему обычные наушники в микшере Windows. При такой конфигурации Beam приостанавливает передачу звука.</p>
      <p v-else-if="routeStatus === 3 && selectedDevice" class="form-text mb-1" role="status">Маршрут пока не подтверждён. Выберите приложение, примените устройство и повторите проверку во время сеанса.</p>
      <p class="form-text mb-0">Проверка маршрута выполняется раз в полсекунды вне потока захвата. Она обнаруживает ошибку настройки, но не заменяет назначение выхода приложения в Windows. Windows 7 / 8 не входят в список поддерживаемых систем Beam.</p>
    </div>
    <p v-if="error" role="alert" class="text-danger mt-2 mb-0">{{ error }}</p>
    <p v-else-if="!deviceMode && loaded && !available" class="form-text mb-0">На этой Windows недоступно исключение без драйвера. Выберите «Раздельные аудиоустройства» для Windows 10.</p>
    <p v-else-if="!deviceMode" class="form-text mb-0">Требуются обновления Windows 10 2004 или новее; рекомендуется 22H2. Исключается одно приложение вместе с дочерними процессами. Несколько независимых звучащих копий приостанавливают передачу звука. Пока приложение работает, захватываются все устройства воспроизведения. Программа отслеживается раз в секунду: в первую секунду после запуска её звук ещё может попасть в трансляцию. Если активация API завершается ошибкой, звук приостанавливается — установите обновления Windows или выберите раздельные аудиоустройства. Сохраните и примените настройки перед новым подключением.</p>
  </section>
</template>
