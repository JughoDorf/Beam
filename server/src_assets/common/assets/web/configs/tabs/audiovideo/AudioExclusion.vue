<script setup>
import {computed, onMounted, ref} from 'vue'
const props = defineProps(['config'])
const available = ref(false)
const loaded = ref(false)
const applications = ref([])
const audible = ref([])
const error = ref('')
// Same rule as the server (src/beam/audio_exclusion.h): one EXE file name, no path or config characters.
const valid = computed(() => {
  const name = props.config.beam_audio_exclude_app || ''
  return name === '' || (name.length > 4 && name.length <= 128 && name.toLowerCase().endsWith('.exe') &&
    !/[\u0000-\u001f\u007f\/\\:;="<>|*?#]/.test(name) && name.trim() === name)
})
const excluded = computed(() => (props.config.beam_audio_exclude_app || '').toLowerCase())
async function refresh() {
  error.value = ''
  try {
    const response = await fetch('./api/audio-applications', {credentials: 'include'})
    if (!response.ok) throw new Error('Не удалось получить список приложений. Проверьте вход в веб-панель.')
    const result = await response.json()
    available.value = result.supported === true
    applications.value = result.applications || []
    audible.value = result.audio || []
    loaded.value = true
  } catch (e) { error.value = e.message }
}
function choose(name) { props.config.beam_audio_exclude_app = name }
onMounted(refresh)
</script>

<template>
  <section class="card p-3 mb-3">
    <h3 class="h5">Исключение звука приложения</h3>
    <p class="form-text mt-0">Звук выбранного приложения не попадает в трансляцию, но продолжает звучать на этом ПК. Это убирает эхо голосового чата и звуковую петлю при встречных сеансах Beam, когда вы смотрите другой ПК, а он смотрит ваш.</p>
    <label for="beam_audio_exclude_app" class="form-label">Не передавать звук</label>
    <div class="d-flex flex-wrap gap-2">
      <input id="beam_audio_exclude_app" class="form-control flex-grow-1" style="min-width: 180px; width: auto"
        list="beam-audio-apps" v-model="props.config.beam_audio_exclude_app" :disabled="!available"
        :class="{'is-invalid': !valid}" maxlength="128" placeholder="Без исключений — оставьте пустым" />
      <datalist id="beam-audio-apps">
        <option value="Beam.exe">Beam</option><option value="Discord.exe">Discord</option>
        <option value="Telegram.exe">Telegram</option>
        <option v-for="app in applications" :key="app" :value="app" />
      </datalist>
      <button type="button" class="btn btn-outline-secondary" @click="refresh">Обновить список</button>
      <button type="button" class="btn btn-outline-secondary" :disabled="!props.config.beam_audio_exclude_app" @click="choose('')">Выключить</button>
    </div>
    <p v-if="!valid" class="text-danger mt-2 mb-0">Укажите только имя файла программы, например Discord.exe — без пути и символов / \ : ; = # " &lt; &gt; | * ?</p>
    <div v-if="available" class="d-flex flex-wrap gap-2 mt-2 align-items-center">
      <span class="form-text m-0">Быстрый выбор:</span>
      <button type="button" class="btn btn-sm" :class="excluded === 'beam.exe' ? 'btn-primary' : 'btn-outline-primary'"
        @click="choose('Beam.exe')">Beam — встречные сеансы</button>
      <button v-for="app in audible.filter(a => a.toLowerCase() !== 'beam.exe')" :key="'audio-' + app" type="button"
        class="btn btn-sm" :class="excluded === app.toLowerCase() ? 'btn-primary' : 'btn-outline-secondary'"
        :title="'Сейчас воспроизводит звук'" @click="choose(app)">♪ {{ app }}</button>
    </div>
    <p v-if="error" role="alert" class="text-danger mt-2 mb-0">{{ error }}</p>
    <p v-else-if="loaded && !available" class="form-text mb-0">Эта Windows не поддерживает исключение приложения: нужна сборка 20348 или новее (Windows 11). На Windows 10 петлю разрывают так: на одной из сторон выключите «Звук» на главном экране клиента Beam перед подключением, либо направьте звук клиента Beam на другое устройство (Параметры → Система → Звук → Громкость приложений), чем то, которое захватывает сервер.</p>
    <p v-else class="form-text mb-0">Можно выбрать любую программу из списка или указать имя её EXE. Исключается одно приложение вместе с дочерними процессами; если открыто несколько отдельных копий, исключается та, что воспроизводит звук, а если звук идёт сразу из нескольких — передача звука приостанавливается. Пока приложение работает, захватываются все устройства воспроизведения, а не только выбранный аудиовыход. Программа отслеживается раз в секунду, поэтому в первую секунду после её запуска звук ещё может попасть в трансляцию. Сохраните и примените настройки перед новым подключением.</p>
  </section>
</template>
