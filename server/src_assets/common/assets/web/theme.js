const getStoredTheme = () => localStorage.getItem('theme')
const setStoredTheme = theme => localStorage.setItem('theme', theme)

export const getPreferredTheme = () => {
    return getStoredTheme() || 'auto'
}

// Define which themes are dark (for Bootstrap compatibility)
const darkThemes = new Set([
    'dark',
    'dracula',
    'ember',
    'midnight',
    'mocha',
    'moonlight',
    'nord',
    'rose-pine',
    'slate',
    'swiss-dark',
])

const setTheme = theme => {
    const resolvedTheme = theme === 'auto'
        ? (window.matchMedia('(prefers-color-scheme: dark)').matches ? 'swiss-dark' : 'swiss-light')
        : theme
    // Bootstrap keeps its semantic light/dark values; our palette keeps its name.
    const bsTheme = darkThemes.has(resolvedTheme) ? 'dark' : 'light'
    document.documentElement.dataset.bsTheme = bsTheme
    document.documentElement.dataset.theme = resolvedTheme
    console.log(`Theme set to: ${theme} (resolved: ${resolvedTheme}, Bootstrap: ${bsTheme})`)
}

export const showActiveTheme = (theme, focus = false) => {
    const themeSwitcher = document.querySelector('#bd-theme')

    if (!themeSwitcher) {
        return
    }

    const themeSwitcherText = document.querySelector('#bd-theme-text')
    const activeThemeIcon = document.querySelector('.theme-icon-active svg')
    const btnToActive = document.querySelector(`[data-bs-theme-value="${theme}"]`)

    if (!btnToActive) {
        return
    }

    const btnIcon = btnToActive.querySelector('svg')

    if (!activeThemeIcon || !btnIcon) {
        return
    }

    document.querySelectorAll('[data-bs-theme-value]').forEach(element => {
        element.classList.remove('active')
        element.setAttribute('aria-pressed', 'false')
    })

    btnToActive.classList.add('active')
    btnToActive.setAttribute('aria-pressed', 'true')

    // Clone the SVG icon from the active button to the theme switcher
    const clonedIcon = btnIcon.cloneNode(true)
    activeThemeIcon.parentNode.replaceChild(clonedIcon, activeThemeIcon)

    const choiceLabel = btnToActive.getAttribute('aria-label') || btnToActive.textContent.trim()
    const themeSwitcherLabel = `${themeSwitcherText.textContent} (${choiceLabel})`
    themeSwitcher.setAttribute('aria-label', themeSwitcherLabel)

    if (focus) {
        themeSwitcher.focus()
    }
}

const applyTheme = theme => {
    setStoredTheme(theme)
    setTheme(theme)
    showActiveTheme(theme, true)
}

const pickRandomTheme = () => {
    const current = getStoredTheme()
    const values = Array.from(document.querySelectorAll('[data-bs-theme-value]'))
        .map(el => el.dataset.bsThemeValue)
        .filter(value => value !== 'auto' && value !== current)
    return values[Math.floor(Math.random() * values.length)]  // NOSONAR(javascript:S2245) random not used for cryptography here
}

export function setupThemeToggleListener() {
    document.querySelectorAll('[data-bs-theme-value]')
        .forEach(toggle => {
            toggle.addEventListener('click', () => applyTheme(toggle.dataset.bsThemeValue))
        })

    const randomToggle = document.querySelector('#bd-theme-random')
    if (randomToggle) {
        randomToggle.addEventListener('click', () => applyTheme(pickRandomTheme()))
    }

    showActiveTheme(getPreferredTheme(), false)
}

let themeLoaded = false
export function loadAutoTheme() {
    if (themeLoaded) return
    themeLoaded = true;
    (() => {
        'use strict'

        setTheme(getPreferredTheme())

        window.matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => {
            const storedTheme = getStoredTheme()
            // An unset preference follows the same system mode as explicit 'auto'.
            if (storedTheme === 'auto' || !storedTheme) {
                setTheme(getPreferredTheme())
            }
        })

        window.addEventListener('DOMContentLoaded', () => {
            showActiveTheme(getPreferredTheme())
        })
    })()
}
