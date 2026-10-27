.pragma library

// Shared immutable palettes; controls only bind to the selected palette.
var beamLight = {
    "background": "#F2F5FA",
    "toolbar": "#FFFFFF",
    "toolbarBorder": "#E1E7F0",
    "surface": "#FFFFFF",
    "surfaceHover": "#F0F4FB",
    "border": "#D6DFEB",
    "accent": "#2864D8",
    "accentHover": "#1C53BE",
    "accentSoft": "#E8F0FF",
    "accentText": "#2458B5",
    "text": "#19263C",
    "textSecondary": "#5E6C81",
    "online": "#248254",
    "warning": "#A96A23",
    "offline": "#8D9BAC",
    "monitor": "#EBF0F7",
    "monitorBorder": "#D8E1EC",
    "selectionLine": "#3776E5",
    "primaryText": "#FFFFFF"
};

var beamDark = {
    "background": "#111823",
    "toolbar": "#172130",
    "toolbarBorder": "#29374A",
    "surface": "#1C2839",
    "surfaceHover": "#243449",
    "border": "#314259",
    "accent": "#76A8FF",
    "accentHover": "#8BB5FF",
    "accentSoft": "#213B61",
    "accentText": "#ADCFFF",
    "text": "#E9EFF8",
    "textSecondary": "#A4B3C8",
    "online": "#68C997",
    "warning": "#E5B36C",
    "offline": "#8190A4",
    "monitor": "#142031",
    "monitorBorder": "#35465E",
    "selectionLine": "#3873DD",
    "primaryText": "#FFFFFF"
};

var swissLight = {
    "background": "#F5F3EE",
    "toolbar": "#FAF9F5",
    "toolbarBorder": "#DAD7CE",
    "surface": "#FDFCF9",
    "surfaceHover": "#F0EEE6",
    "border": "#D4D2C7",
    "accent": "#29372F",
    "accentHover": "#405247",
    "accentSoft": "#E5EBE0",
    "accentText": "#354D3C",
    "text": "#252E28",
    "textSecondary": "#636F64",
    "online": "#397D54",
    "warning": "#A56B30",
    "offline": "#8E968C",
    "monitor": "#E9ECE3",
    "monitorBorder": "#D1D8CB",
    "selectionLine": "#C18E5C",
    "primaryText": "#FFFFFF"
};

var swissDark = {
    "background": "#151C19",
    "toolbar": "#19221D",
    "toolbarBorder": "#344339",
    "surface": "#202C24",
    "surfaceHover": "#29392E",
    "border": "#374B3E",
    "accent": "#DCE7D8",
    "accentHover": "#F1F6ED",
    "accentSoft": "#304536",
    "accentText": "#C5DDC5",
    "text": "#E8EFE5",
    "textSecondary": "#ABBBAA",
    "online": "#84C49B",
    "warning": "#DFB882",
    "offline": "#899E8E",
    "monitor": "#17271D",
    "monitorBorder": "#3A4D3F",
    "selectionLine": "#CEA273",
    "primaryText": "#1C2C20"
};

function resolve(swiss, dark) {
    return swiss ? (dark ? swissDark : swissLight) : (dark ? beamDark : beamLight);
}
