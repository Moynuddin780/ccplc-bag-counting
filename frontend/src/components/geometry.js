// Counting-geometry constants and helpers shared by the zone editor and the camera page.
export const ZONE_MAX_POINTS = 8;
export const DEFAULT_LINE = { x1: 0.15, y1: 0.55, x2: 0.85, y2: 0.55 };

// A 3-D zone's roof has one corner above each floor corner.
export const roofFits = (floor, roof) =>
  Array.isArray(roof) && Array.isArray(floor) && floor.length >= 3 && roof.length === floor.length;

// Roof for a freshly closed floor: about half the floor's depth high, posts nearer the camera (lower in
// the picture) a little taller, as perspective makes them. The operator fine-tunes it in the editor.
export function defaultRoof(floor) {
  const ys = floor.map((p) => p[1]);
  const minY = Math.min(...ys), maxY = Math.max(...ys);
  const h = Math.max(0.05, Math.min(0.25, (maxY - minY) * 0.5));
  return floor.map(([x, y]) => {
    const t = maxY > minY ? (y - minY) / (maxY - minY) : 0.5;
    return [x, Number(Math.max(0, y - h * (0.8 + 0.4 * t)).toFixed(4))];
  });
}
