# Server themes

The server web interface offers **Neo-Swiss → Light / Dark** beside the existing
theme groups. The choice uses the existing `theme` local-storage key with values
`swiss-light` and `swiss-dark`; it persists across page loads. Bootstrap receives
`light` or `dark` respectively so its dialogs, native form controls and other
components follow the selected appearance. Automatic mode retains its existing
system light/dark behavior.

Neo-Swiss follows the desktop client's warm paper / deep green palette, compact
corners, restrained borders and Onest typography. The web palette strengthens
small secondary text and input borders for contrast. Filled semantic buttons
have complete hover, active, focus and disabled palettes. Pale controls in the
dark style use dark check marks, radio dots, switch knobs and progress text.
The font applies only to the new style; existing theme palettes and fonts remain
available.

The bundled font is the same pinned `Onest-Variable.ttf` used by the client:

- SHA-256: `966c5c29b4755da84b6854d5c21dd4eaa2420225d0e9874de602de176d4a9f31`.
- Web assets: `server/src_assets/common/assets/web/public/assets/fonts/`.
- License: `Onest-OFL.txt` in that directory (SIL Open Font License 1.1).
- The browser loads the font locally; no external font service is required.

The theme button and individual choices expose accessible names and selected
states. The menu supports Bootstrap's arrow-key navigation and Escape focus
return, constrains its width and height to the viewport, and scrolls to all
existing themes. With the navigation collapsed, it opens below the fixed header
area so a short phone screen can still reach the choices.

Regression commands and the synthetic API boundary are documented in
`server/tests/web/README.md`. The browser checks cover the four standard/Swiss
light/dark combinations across seven pages at 360, 768 and 1440 pixels, plus a
360 × 520 theme menu. Contrast checks use computed browser colors, including
semantic button states and secondary text against every Swiss surface.
