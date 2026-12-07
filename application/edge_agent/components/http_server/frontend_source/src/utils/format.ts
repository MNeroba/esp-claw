/**
 * Single source of truth for every value rendered on the System Status page.
 *
 * Rules encoded here (see docs/development/status-api-schema.md):
 *  - `null` / `undefined` / non-finite values mean "unknown", never `0`.
 *  - a number and its unit are joined with a non-breaking space (or directly,
 *    for `%`) so the browser can never split them across lines;
 *  - formatting is locale-aware (`ru-RU` / `en-US`) using the active UI locale;
 *  - Intl formatters are cached per locale so refresh ticks allocate nothing.
 */
import { currentLocale, t, type Locale, type TKey } from '../i18n';

const INTL_LOCALES: Record<Locale, string> = { en: 'en-US', ru: 'ru-RU' };

/** No-break space: keeps "185,8 KiB", "-58 dBm" and "240 MHz" together. */
const NBSP = '\u00A0';

const UNKNOWN_FALLBACK = '—';
const BYTE_UNITS = ['KiB', 'MiB', 'GiB'] as const;
const SECONDS_PER_MINUTE = 60;
const SECONDS_PER_HOUR = 3600;
const SECONDS_PER_DAY = 86400;
/** Anything before 2001-09-09 is treated as "clock not set". */
const MIN_VALID_UNIX_SECONDS = 1_000_000_000;
const GIT_COMMIT_SHORT_LENGTH = 8;

const NUMBER_FORMATS = new Map<string, Intl.NumberFormat>();
const CURRENCY_FORMATS = new Map<string, Intl.NumberFormat>();
const DATE_TIME_FORMATS = new Map<Locale, Intl.DateTimeFormat>();

function numberFormat(fractionDigits: number): Intl.NumberFormat {
  const locale = currentLocale();
  const key = `${locale}:${fractionDigits}`;
  let formatter = NUMBER_FORMATS.get(key);
  if (!formatter) {
    formatter = new Intl.NumberFormat(INTL_LOCALES[locale], {
      minimumFractionDigits: 0,
      maximumFractionDigits: fractionDigits,
    });
    NUMBER_FORMATS.set(key, formatter);
  }
  return formatter;
}

function currencyFormat(fractionDigits: number): Intl.NumberFormat {
  const locale = currentLocale();
  const key = `${locale}:${fractionDigits}`;
  let formatter = CURRENCY_FORMATS.get(key);
  if (!formatter) {
    formatter = new Intl.NumberFormat(INTL_LOCALES[locale], {
      style: 'currency',
      currency: 'USD',
      minimumFractionDigits: 0,
      maximumFractionDigits: fractionDigits,
    });
    CURRENCY_FORMATS.set(key, formatter);
  }
  return formatter;
}

function dateTimeFormat(): Intl.DateTimeFormat {
  const locale = currentLocale();
  let formatter = DATE_TIME_FORMATS.get(locale);
  if (!formatter) {
    formatter = new Intl.DateTimeFormat(INTL_LOCALES[locale], {
      dateStyle: 'short',
      timeStyle: 'medium',
    });
    DATE_TIME_FORMATS.set(locale, formatter);
  }
  return formatter;
}

function word(key: TKey): string {
  return (t(key) as string | undefined) ?? key;
}

function isNumber(value: number | null | undefined): value is number {
  return value !== null && value !== undefined && Number.isFinite(value);
}

/** Localized "no data" placeholder used for every unknown value. */
export function unknownValue(): string {
  return word('statusNoData');
}

/** Short neutral placeholder for dense table cells. */
export function placeholderValue(): string {
  return UNKNOWN_FALLBACK;
}

export function formatNumber(value: number | null | undefined, fractionDigits = 0): string {
  if (!isNumber(value)) return unknownValue();
  return numberFormat(fractionDigits).format(value);
}

/** Counters (tokens, requests, sessions): thousands separators, integers.
 * Values outside the safe-integer range cannot be trusted (a malformed u64 in
 * JSON arrives rounded), so they are treated as unknown. */
export function formatCount(value: number | null | undefined): string {
  if (value !== null && value !== undefined && Number.isFinite(value) && !Number.isSafeInteger(value)) {
    return unknownValue();
  }
  return formatNumber(value, 0);
}

/** Percentage with the sign attached to the number: "42,5%". */
export function formatPercent(value: number | null | undefined, fractionDigits = 1): string {
  if (!isNumber(value)) return unknownValue();
  const clamped = Math.min(100, Math.max(0, value));
  return `${numberFormat(fractionDigits).format(clamped)}%`;
}

/** Temperature with one decimal and an attached unit: "31,2 °C". */
export function formatTemperature(celsius: number | null | undefined): string {
  if (!isNumber(celsius)) return unknownValue();
  return `${numberFormat(1).format(celsius)}${NBSP}°C`;
}

/** Binary units (KiB/MiB/GiB), at most one decimal. */
export function formatBytes(bytes: number | null | undefined): string {
  if (!isNumber(bytes)) return unknownValue();
  const value = Math.max(0, Math.trunc(bytes));
  if (value < 1024) return `${numberFormat(0).format(value)}${NBSP}B`;
  let scaled = value / 1024;
  let unit = 0;
  while (scaled >= 1024 && unit < BYTE_UNITS.length - 1) {
    scaled /= 1024;
    unit += 1;
  }
  return `${numberFormat(1).format(scaled)}${NBSP}${BYTE_UNITS[unit] ?? 'KiB'}`;
}

export function formatRssi(dbm: number | null | undefined): string {
  if (!isNumber(dbm)) return unknownValue();
  return `${Math.round(dbm)}${NBSP}dBm`;
}

export function formatMhz(mhz: number | null | undefined): string {
  if (!isNumber(mhz)) return unknownValue();
  return `${Math.round(mhz)}${NBSP}MHz`;
}

/** Compact localized duration: ms → s → min → h. */
export function formatDuration(ms: number | null | undefined): string {
  if (!isNumber(ms)) return unknownValue();
  const totalMs = Math.max(0, Math.round(ms));
  if (totalMs < 1000) return `${numberFormat(0).format(totalMs)}${NBSP}${word('unitMs')}`;
  const seconds = totalMs / 1000;
  if (seconds < SECONDS_PER_MINUTE) {
    return `${numberFormat(1).format(seconds)}${NBSP}${word('unitSeconds')}`;
  }
  const minutes = Math.floor(seconds / SECONDS_PER_MINUTE);
  const restSeconds = Math.round(seconds % SECONDS_PER_MINUTE);
  if (minutes < SECONDS_PER_MINUTE) {
    return restSeconds > 0
      ? `${numberFormat(0).format(minutes)}${NBSP}${word('unitMinutes')} ${numberFormat(0).format(restSeconds)}${NBSP}${word('unitSeconds')}`
      : `${numberFormat(0).format(minutes)}${NBSP}${word('unitMinutes')}`;
  }
  const hours = Math.floor(minutes / SECONDS_PER_MINUTE);
  const restMinutes = minutes % SECONDS_PER_MINUTE;
  return restMinutes > 0
    ? `${numberFormat(0).format(hours)}${NBSP}${word('unitHours')} ${numberFormat(0).format(restMinutes)}${NBSP}${word('unitMinutes')}`
    : `${numberFormat(0).format(hours)}${NBSP}${word('unitHours')}`;
}

/** One uptime format for the whole page: "2 ч 3 мин". */
export function formatUptime(seconds: number | null | undefined): string {
  if (!isNumber(seconds)) return unknownValue();
  const total = Math.max(0, Math.floor(seconds));
  const days = Math.floor(total / SECONDS_PER_DAY);
  const hours = Math.floor((total % SECONDS_PER_DAY) / SECONDS_PER_HOUR);
  const minutes = Math.floor((total % SECONDS_PER_HOUR) / SECONDS_PER_MINUTE);
  const restSeconds = total % SECONDS_PER_MINUTE;
  if (days > 0) {
    return `${numberFormat(0).format(days)}${NBSP}${word('unitDays')} ${numberFormat(0).format(hours)}${NBSP}${word('unitHours')}`;
  }
  if (hours > 0) {
    return `${numberFormat(0).format(hours)}${NBSP}${word('unitHours')} ${numberFormat(0).format(minutes)}${NBSP}${word('unitMinutes')}`;
  }
  if (minutes > 0) {
    return `${numberFormat(0).format(minutes)}${NBSP}${word('unitMinutes')} ${numberFormat(0).format(restSeconds)}${NBSP}${word('unitSeconds')}`;
  }
  return `${numberFormat(0).format(restSeconds)}${NBSP}${word('unitSeconds')}`;
}

function validUnixSeconds(seconds: number | null | undefined): number | null {
  if (!isNumber(seconds) || seconds < MIN_VALID_UNIX_SECONDS) return null;
  return seconds;
}

/** Localized date + time, e.g. "07.12.2026, 02:03:20". */
export function formatDateTime(seconds: number | null | undefined): string {
  const valid = validUnixSeconds(seconds);
  if (valid === null) return unknownValue();
  return dateTimeFormat().format(valid * 1000);
}

/** Cost in USD with precision that keeps sub-cent amounts meaningful. */
export function formatCost(usd: number | null | undefined): string {
  if (!isNumber(usd)) return unknownValue();
  const magnitude = Math.abs(usd);
  const digits = magnitude > 0 && magnitude < 0.01 ? 6 : magnitude < 1 ? 4 : 2;
  return currencyFormat(digits).format(usd);
}

/** Short git commit hash (7–8 characters), never wrapped. */
export function formatCommit(hash: string | null | undefined): string {
  const value = (hash ?? '').trim();
  if (!value) return unknownValue();
  return value.slice(0, GIT_COMMIT_SHORT_LENGTH);
}

/** Plain text values (board, SoC, reset reason, identifiers). */
export function formatText(value: string | number | null | undefined): string {
  if (value === null || value === undefined) return unknownValue();
  if (typeof value === 'number') return Number.isFinite(value) ? numberFormat(0).format(value) : unknownValue();
  const text = value.trim();
  return text.length > 0 ? text : unknownValue();
}

/** Derived percentage that tolerates missing operands. */
export function percentOf(used: number | null | undefined, total: number | null | undefined): number | null {
  if (!isNumber(used) || !isNumber(total) || total <= 0) return null;
  return Math.min(100, Math.max(0, (used / total) * 100));
}

/** Difference used by the PSRAM "physical vs heap" explanation. */
export function difference(physical: number | null | undefined, heap: number | null | undefined): number | null {
  if (!isNumber(physical) || !isNumber(heap)) return null;
  return Math.max(0, physical - heap);
}
