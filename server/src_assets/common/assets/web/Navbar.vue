<template>
  <nav class="navbar navbar-dark navbar-expand-lg navbar-background header">
    <div class="container">
      <a class="navbar-brand d-flex align-items-center gap-2 fw-bold" href="./" title="Beam">
        <img src="/images/beam.ico" width="30" height="30" alt="">Beam
      </a>
      <button class="navbar-toggler" type="button" data-bs-toggle="collapse" data-bs-target="#beamNavigation"
              aria-controls="beamNavigation" aria-expanded="false" aria-label="Открыть меню">
        <span class="navbar-toggler-icon"></span>
      </button>
      <div class="collapse navbar-collapse" id="beamNavigation">
        <ul class="navbar-nav me-auto mb-2 mb-lg-0">
          <li v-for="item in items" :key="item.path" class="nav-item">
            <a class="nav-link" :class="{ active: isActive(item.path) }" :href="item.path"
               :aria-current="isActive(item.path) ? 'page' : undefined">
              <i :class="item.icon" aria-hidden="true"></i> {{ item.label }}
            </a>
          </li>
          <li class="nav-item"><ThemeToggle /></li>
        </ul>
      </div>
    </div>
  </nav>
</template>
<script setup>
import ThemeToggle from './ThemeToggle.vue'
const items = [
  { path: './', label: 'Главная', icon: 'fas fa-fw fa-home' },
  { path: './screens', label: 'Экраны', icon: 'fas fa-fw fa-desktop' },
  { path: './users', label: 'Пользователи', icon: 'fas fa-fw fa-users' },
  { path: './config', label: 'Настройки', icon: 'fas fa-fw fa-cog' },
  { path: './troubleshooting', label: 'Диагностика', icon: 'fas fa-fw fa-stethoscope' },
]
function isActive(path) {
  return new URL(path, location.href).pathname.replace(/\/$/, '') === location.pathname.replace(/\/$/, '')
}
</script>
<style>
.navbar-background { background: #2563eb; }
.header .nav-link { color: rgba(255, 255, 255, .8); }
.header .nav-link.active, .header .nav-link:hover { color: white; }
.header .nav-link.active { font-weight: 600; }
.form-control::placeholder { opacity: .5; }
</style>
