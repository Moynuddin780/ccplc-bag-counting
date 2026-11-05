// Dark / light palettes. `C` is one shared object: the app copies the active palette into it
// before each render, so every component and the injected <style> block use the same colours.
export const DARK_THEME = {
  bg: "#0B0F14",
  panel: "#121922",
  panelHi: "#182230",
  line: "#243240",
  lineHi: "#33465A",
  text: "#D7E2EC",
  dim: "#7C8FA3",
  faint: "#4C5E70",
  pcc: "#3FC1E8",
  opc: "#F2A93B",
  green: "#2FBF71",
  yellow: "#F5B301",
  red: "#E5484D",
  redDeep: "#8F1D26",
};

export const LIGHT_THEME = {
  bg: "#F3F6FA",
  panel: "#FFFFFF",
  panelHi: "#EAF0F6",
  line: "#D3DDE8",
  lineHi: "#B5C4D3",
  text: "#1A2B3B",
  dim: "#5A6F84",
  faint: "#8A9BAD",
  pcc: "#0B7CA3",
  opc: "#B86E05",
  green: "#17844C",
  yellow: "#9C7400",
  red: "#C7323A",
  redDeep: "#7A1219",
};

// Colours drawn on top of camera video: fixed, readable in both themes.
export const VIDEO = {
  text: "#E6EEF5",
  dim: "#9FB0C0",
  scrim: "rgba(5,8,12,.72)",
  zone: "#FFD54A",
};

export const C = { ...DARK_THEME };
export const THEME_KEY = "ccplc-theme";

// Typography (VisionX): Inter for text, Space Grotesk for headings and counters, JetBrains Mono for data.
export const FONT = "'Inter', system-ui, sans-serif";
export const DISP = "'Space Grotesk', 'Inter', sans-serif";
export const MONO = "'JetBrains Mono', ui-monospace, monospace";

// CSS custom properties for the UI kit, generated from the active palette.
export const cssVars = (c) => `
  --bg:${c.bg}; --panel:${c.panel}; --panel2:${c.bg}; --panelHi:${c.panelHi};
  --line:${c.line}; --lineHi:${c.lineHi}; --ink:${c.text}; --mut:${c.dim}; --dim:${c.faint};
  --acc:${c.pcc}; --pcc:${c.pcc}; --opc:${c.opc}; --green:${c.green}; --gold:${c.yellow};
  --red:${c.red}; --track:${c.line}; --shadow:${c === LIGHT_THEME || c.bg === LIGHT_THEME.bg ? "rgba(20,40,60,.14)" : "rgba(0,0,0,.45)"};
  --zone:${VIDEO.zone};
`;
