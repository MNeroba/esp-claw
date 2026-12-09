/** Single persisted LED setting; keep the version/field order in sync with app_indicator.h. */
export const INDICATOR_DEFAULT = '1,off,10,22c55e,ffffff,ef4444,22c55e,38bdf8,2563eb,a855f7,f59e0b';
export const INDICATOR_PHASES = ['boot', 'offline', 'idle', 'context', 'llm', 'tool', 'error'] as const;
export type IndicatorPhase = typeof INDICATOR_PHASES[number];
export type IndicatorMode = 'off' | 'auto' | 'manual';
export type IndicatorConfig = {
  mode: IndicatorMode;
  brightness: number;
  manual: string;
  palette: Record<IndicatorPhase, string>;
};

export function decodeIndicator(value: string): IndicatorConfig | null {
  if (value.length >= 80) return null;
  const parts = value.split(',');
  const [version, mode, brightnessText, manual, ...colors] = parts;
  if (parts.length !== 11 || version !== '1' ||
      (mode !== 'off' && mode !== 'auto' && mode !== 'manual') ||
      !/^\d{1,3}$/.test(brightnessText ?? '') ||
      ![manual, ...colors].every(color => /^[0-9a-f]{6}$/i.test(color ?? ''))) return null;
  const brightness = Number(brightnessText);
  if (brightness > 100) return null;
  const palette = Object.fromEntries(INDICATOR_PHASES.map((phase, index) => [phase, '#' + colors[index]!.toLowerCase()])) as Record<IndicatorPhase, string>;
  return { mode, brightness, manual: '#' + manual!.toLowerCase(), palette };
}

export function encodeIndicator(config: IndicatorConfig): string {
  const value = ['1', config.mode, String(config.brightness), config.manual.slice(1),
    ...INDICATOR_PHASES.map(phase => config.palette[phase].slice(1))].join(',').toLowerCase();
  if (!decodeIndicator(value)) throw new Error('Invalid LED indicator settings');
  return value;
}

export function indicatorDefault(): IndicatorConfig {
  return decodeIndicator(INDICATOR_DEFAULT)!;
}
