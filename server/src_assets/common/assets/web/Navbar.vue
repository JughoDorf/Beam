<template>
  <nav class="navbar navbar-expand-xl navbar-sunshine header">
    <div class="container-fluid beam-nav-container">
      <a class="navbar-brand d-flex align-items-center gap-2 fw-bold" href="./" title="Beam"><img src="/images/beam.ico" width="34" height="34" alt="">Beam<span class="beam-server-label">сервер</span></a>
      <button class="navbar-toggler" type="button" data-bs-toggle="collapse" data-bs-target="#beamNavigation" aria-controls="beamNavigation" aria-expanded="false" aria-label="Открыть меню"><Menu :size="24" /></button>
      <div class="collapse navbar-collapse" id="beamNavigation">
        <ul class="navbar-nav me-auto mb-2 mb-xl-0">
          <li v-for="item in items" :key="item.path" class="nav-item"><a class="nav-link" :class="{ active: isActive(item.path) }" :href="item.path" :aria-current="isActive(item.path) ? 'page' : undefined"><component :is="item.icon" :size="18" aria-hidden="true" />{{ item.label }}</a></li>
        </ul>
        <ThemeToggle />
      </div>
    </div>
  </nav>
</template>
<script setup>
import ThemeToggle from './ThemeToggle.vue'
import { House, Monitor, Users, Settings, Activity, Menu, Globe } from '@lucide/vue'
const items = [
  { path: './', label: 'Главная', icon: House },
  { path: './screens', label: 'Экраны', icon: Monitor },
  { path: './users', label: 'Пользователи', icon: Users },
  { path: './internet', label: 'Интернет', icon: Globe },
  { path: './config', label: 'Настройки', icon: Settings },
  { path: './troubleshooting', label: 'Диагностика', icon: Activity },
]
function isActive(path) { return new URL(path, location.href).pathname.replace(/\/$/, '') === location.pathname.replace(/\/$/, '') }
</script>
