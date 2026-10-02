<script setup>
// Beam: one password input with buttons to show or hide it, copy it and make up a new one
// (6 to 10 characters). v-model is the password. Other attributes (id, required,
// minlength, autocomplete, placeholder) go to the input.
import { ref, onBeforeUnmount } from 'vue'
import { copyText, generatePassword } from './password_utils'

defineOptions({ inheritAttrs: false })

const password = defineModel({ type: String, default: '' })
defineProps({
  copy: { type: Boolean, default: true },
  generate: { type: Boolean, default: true },
})

const visible = ref(false)
const copied = ref(false)
const copyFailed = ref(false)
let copiedTimer = null

async function copyPassword() {
  copyFailed.value = false
  try {
    await copyText(password.value)
    copied.value = true
    clearTimeout(copiedTimer)
    copiedTimer = setTimeout(() => {
      copied.value = false
    }, 2000)
  } catch {
    copyFailed.value = true
  }
}

function makeUp() {
  password.value = generatePassword(6, 10)
  visible.value = true
  copied.value = false
  copyFailed.value = false
}

onBeforeUnmount(() => clearTimeout(copiedTimer))
</script>

<template>
  <div class="input-group">
    <input v-bind="$attrs" v-model="password" :type="visible ? 'text' : 'password'" class="form-control"
           spellcheck="false" autocapitalize="off">
    <button type="button" class="btn btn-outline-secondary" :aria-pressed="visible"
            :title="visible ? 'Скрыть пароль' : 'Показать пароль'" @click="visible = !visible">
      <i :class="visible ? 'fas fa-eye-slash' : 'fas fa-eye'"></i>
    </button>
    <button v-if="copy" type="button" class="btn btn-outline-secondary" :disabled="!password"
            :title="copied ? 'Скопировано' : 'Скопировать пароль'" @click="copyPassword">
      <i :class="copied ? 'fas fa-check text-success' : 'fas fa-copy'"></i>
    </button>
    <button v-if="generate" type="button" class="btn btn-outline-secondary"
            title="Придумать пароль (6–10 символов)" @click="makeUp">
      <i class="fas fa-dice"></i>
    </button>
  </div>
  <div v-if="copied" class="form-text text-success" role="status">Пароль скопирован</div>
  <div v-if="copyFailed" class="form-text text-danger" role="alert">Браузер не дал скопировать — выделите пароль и скопируйте вручную</div>
</template>
