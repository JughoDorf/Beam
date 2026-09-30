// Beam: passwords made up in the web panel. Letters and digits without the look-alikes
// (0/O, 1/l/I), so a password read off the screen is typed right the first time.
const LETTERS = 'ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'
const DIGITS = '23456789'
const ALPHABET = LETTERS + DIGITS

/**
 * A random password of minLength to maxLength characters, with at least one letter
 * and one digit, from the browser's cryptographic random source.
 */
export function generatePassword(minLength = 6, maxLength = 10) {
  for (;;) {
    const random = new Uint32Array(maxLength + 1)
    crypto.getRandomValues(random)
    const length = minLength + (random[0] % (maxLength - minLength + 1))
    let password = ''
    for (let i = 1; i <= length; i++) {
      password += ALPHABET[random[i] % ALPHABET.length]
    }
    if (/[0-9]/.test(password) && /[A-Za-z]/.test(password)) {
      return password
    }
  }
}

/**
 * Put text on the clipboard; throws when the browser refuses.
 */
export async function copyText(text) {
  if (navigator.clipboard && window.isSecureContext) {
    try {
      await navigator.clipboard.writeText(text)
      return
    } catch {
      // Permission denied or no focus: try the old way below
    }
  }
  const area = document.createElement('textarea')
  area.value = text
  area.setAttribute('readonly', '')
  area.style.position = 'fixed'
  area.style.opacity = '0'
  document.body.appendChild(area)
  area.select()
  const copied = document.execCommand('copy')
  document.body.removeChild(area)
  if (!copied) {
    throw new Error('copy refused')
  }
}
