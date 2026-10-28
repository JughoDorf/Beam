# Server themes

The server web interface defaults to **Neo-Swiss** with **Automatic (system)**
appearance. An unset preference and the stored `auto` choice follow the operating
system's light/dark setting using `swiss-light` or `swiss-dark`. The menu calls
this **Автоматически (система)** in Russian and identifies Neo-Swiss as the default
style. The automatic option remains selected when the system appearance changes;
the resolved light/dark palette is not written over the preference.

Users can also choose **Neo-Swiss → Light / Dark** or any existing manual theme.
The choice uses the existing `theme` local-storage key and persists across page
loads. Explicit choices such as `light`, `dark`, `dracula` and `ocean` remain fixed
when the operating system changes appearance. Selecting Automatic resumes system
following. A single `matchMedia` change listener handles updates, without polling
or duplicate listeners when another component mounts. Bootstrap continues to
receive semantic `light`/`dark` values for its controls and dialogs.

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
360 × 520 theme menu. Four additional browser cases cover fresh/automatic mode
under both system appearances, live OS changes, persistence and manual-theme
overrides without extra screenshots. Contrast checks use computed browser colors, including
semantic button states and secondary text against every Swiss surface.
