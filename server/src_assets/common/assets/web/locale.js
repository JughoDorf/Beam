import {createI18n} from "vue-i18n";

// Import only the fallback language files
import en from './public/assets/locale/en.json'
import ru from './public/assets/locale/ru.json'

export default async function() {
    let r = await (await fetch("./api/configLocale", { credentials: 'include' })).json();
    let locale = r.locale ?? "ru";
    document.querySelector('html').setAttribute('lang', locale);
    let messages = {
        en, ru
    };
    try {
        if (locale !== 'en' && locale !== 'ru') {
            let r = await (await fetch(`./assets/locale/${locale}.json`, { credentials: 'include' })).json();
            messages[locale] = r;
        }
    } catch (e) {
        console.error("Failed to download translations", e);
    }
    const i18n = createI18n({
        locale: locale, // set locale
        fallbackLocale: ['ru', 'en'], // Prefer Russian, then use English for untranslated keys.
        messages: messages
    })
    return i18n;
}
