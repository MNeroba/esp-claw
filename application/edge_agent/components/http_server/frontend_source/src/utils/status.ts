/**
 * Presentation semantics for the System Status page.
 *
 * The API reports raw values; this module is the single place that decides how
 * a value is *worded* and *coloured*: context-specific labels instead of
 * generic booleans, and state thresholds shared by KPI bars, tables and cards.
 */
import { t, tf, type TKey } from '../i18n';
import type {
  DeviceStatus,
  LlmRequestStatus,
  NetworkStatus,
  ServiceInfo,
  ServiceState,
  StatusLevel,
} from '../api/client';

export type Tone = 'neutral' | 'good' | 'warn' | 'bad' | 'muted';

/* Thresholds are part of the contract (status-api-schema.md §storage). */
export const USAGE_WARNING_PERCENT = 80;
export const USAGE_CRITICAL_PERCENT = 92;
/* CPU load is not a fill level: reserve red for sustained saturation. */
export const CPU_WARNING_PERCENT = 70;
export const CPU_CRITICAL_PERCENT = 90;
/* Wi-Fi signal quality, following the RSSI → quality mapping of the device. */
export const SIGNAL_GOOD_DBM = -67;
export const SIGNAL_FAIR_DBM = -78;
export const QUALITY_GOOD_PERCENT = 70;
export const QUALITY_FAIR_PERCENT = 40;

export const TONE_TEXT: Record<Tone, string> = {
  neutral: 'text-[var(--color-text-primary)]',
  good: 'text-[var(--color-green)]',
  warn: 'text-[var(--color-orange)]',
  bad: 'text-[var(--color-danger)]',
  muted: 'text-[var(--color-text-muted)]',
};

export const TONE_STATUS_TEXT: Record<Tone, string> = {
  neutral: 'text-[var(--color-text-secondary)]',
  good: 'text-[var(--color-green)]',
  warn: 'text-[var(--color-orange)]',
  bad: 'text-[var(--color-danger)]',
  muted: 'text-[var(--color-text-muted)]',
};

export const TONE_BAR: Record<Tone, string> = {
  neutral: 'bg-[var(--color-text-secondary)]',
  good: 'bg-[var(--color-green)]',
  warn: 'bg-[var(--color-orange)]',
  bad: 'bg-[var(--color-danger)]',
  muted: 'bg-[var(--color-border-strong)]',
};

export const TONE_DOT: Record<Tone, string> = {
  neutral: 'bg-[var(--color-text-secondary)]',
  good: 'bg-[var(--color-green)]',
  warn: 'bg-[var(--color-orange)]',
  bad: 'bg-[var(--color-danger)]',
  muted: 'bg-[var(--color-text-muted)]',
};

export const TONE_CALLOUT: Record<Tone, string> = {
  neutral: 'border-[var(--color-border-subtle)] bg-white/[0.03] text-[var(--color-text-secondary)]',
  good: 'border-[rgba(104,211,145,0.2)] bg-[var(--color-green-dim)] text-[var(--color-green)]',
  warn: 'border-[rgba(246,173,85,0.25)] bg-[rgba(246,173,85,0.08)] text-[var(--color-orange)]',
  bad: 'border-[rgba(248,113,113,0.28)] bg-[rgba(248,113,113,0.08)] text-[var(--color-danger)]',
  muted: 'border-[var(--color-border-subtle)] bg-white/[0.02] text-[var(--color-text-muted)]',
};

function tr(key: TKey): string {
  return (t(key) as string | undefined) ?? key;
}

function finite(value: number | null | undefined): value is number {
  return value !== null && value !== undefined && Number.isFinite(value);
}

/** Fill level of a memory/storage block: 80 % warning, 92 % critical. */
export function usageTone(percent: number | null | undefined): Tone {
  if (!finite(percent)) return 'muted';
  if (percent >= USAGE_CRITICAL_PERCENT) return 'bad';
  if (percent >= USAGE_WARNING_PERCENT) return 'warn';
  return 'good';
}

export function loadTone(percent: number | null | undefined): Tone {
  if (!finite(percent)) return 'muted';
  if (percent >= CPU_CRITICAL_PERCENT) return 'bad';
  if (percent >= CPU_WARNING_PERCENT) return 'warn';
  return 'good';
}

/** A strong signal (-58 dBm) is always good; only genuinely weak signals are red. */
export function signalTone(dbm: number | null | undefined): Tone {
  if (!finite(dbm)) return 'muted';
  if (dbm >= SIGNAL_GOOD_DBM) return 'good';
  if (dbm >= SIGNAL_FAIR_DBM) return 'warn';
  return 'bad';
}

export function qualityTone(percent: number | null | undefined): Tone {
  if (!finite(percent)) return 'muted';
  if (percent >= QUALITY_GOOD_PERCENT) return 'good';
  if (percent >= QUALITY_FAIR_PERCENT) return 'warn';
  return 'bad';
}

/** Downplay "good" so normal values keep the primary text colour; only
 * elevated/critical states colour the value itself. */
export function emphasisTone(tone: Tone): Tone {
  return tone === 'good' ? 'neutral' : tone;
}

export function levelTone(level: StatusLevel | null | undefined): Tone {
  if (level === 'critical') return 'bad';
  if (level === 'warning') return 'warn';
  if (level === 'ok') return 'good';
  return 'muted';
}

export function levelLabel(level: StatusLevel | null | undefined): string {
  if (level === 'critical') return tr('statusLevelCritical');
  if (level === 'warning') return tr('statusLevelWarning');
  if (level === 'ok') return tr('statusLevelOk');
  return tr('statusNoData');
}

/** Level derived from a fill percentage when the firmware does not report one. */
export function percentLevel(percent: number | null | undefined): StatusLevel | null {
  if (!finite(percent)) return null;
  if (percent >= USAGE_CRITICAL_PERCENT) return 'critical';
  if (percent >= USAGE_WARNING_PERCENT) return 'warning';
  return 'ok';
}

/* ── Services ───────────────────────────────────────────────────────────── */

const SERVICE_STATES: ServiceState[] = ['running', 'idle', 'disabled', 'error', 'unavailable'];

/** Accepts both schema v2 `state` and the legacy capitalized `status`. */
export function normalizeServiceState(value: string | null | undefined): ServiceState {
  const normalized = (value ?? '').trim().toLowerCase();
  return (SERVICE_STATES as string[]).includes(normalized)
    ? (normalized as ServiceState)
    : 'unavailable';
}

export function serviceStateOf(service: ServiceInfo): ServiceState {
  const raw = service.state ?? service.status;
  if (raw) return normalizeServiceState(raw);
  if (service.compiled === false) return 'unavailable';
  if (service.configured === false) return 'disabled';
  return 'unavailable';
}

export function serviceTone(state: ServiceState): Tone {
  if (state === 'running') return 'good';
  if (state === 'error') return 'bad';
  if (state === 'idle') return 'neutral';
  return 'muted';
}

export function serviceStateLabel(state: ServiceState): string {
  const keys: Record<ServiceState, TKey> = {
    running: 'statusStateRunning',
    idle: 'statusStateIdle',
    disabled: 'statusStateDisabled',
    error: 'statusStateError',
    unavailable: 'statusStateUnavailable',
  };
  return tr(keys[state]);
}

/* ── Agent ──────────────────────────────────────────────────────────────── */

export function agentStateLabel(value: string | null | undefined): string {
  switch ((value ?? '').trim()) {
    case 'Idle':
      return tr('statusStateIdle');
    case 'Processing':
      return tr('statusAgentProcessing');
    case 'Waiting for LLM':
      return tr('statusAgentWaitingLlm');
    case 'Executing Tool':
      return tr('statusAgentExecutingTool');
    case 'Error':
      return tr('statusStateError');
    case 'Unavailable':
      return tr('statusStateUnavailable');
    default:
      return tr('statusNoData');
  }
}

export function agentStateTone(value: string | null | undefined): Tone {
  switch ((value ?? '').trim()) {
    case 'Idle':
      return 'neutral';
    case 'Processing':
    case 'Waiting for LLM':
    case 'Executing Tool':
      return 'good';
    case 'Error':
      return 'bad';
    default:
      return 'muted';
  }
}

/* ── Time / NTP ─────────────────────────────────────────────────────────── */

export function ntpState(device: DeviceStatus | null | undefined): { label: string; tone: Tone } {
  const status = device?.time?.ntp?.status ?? device?.ntp_status ?? null;
  switch (status) {
    case 'synced':
      return { label: tr('statusNtpSynced'), tone: 'good' };
    case 'waiting':
      return { label: tr('statusNtpWaiting'), tone: 'neutral' };
    case 'disabled':
      return { label: tr('statusNtpDisabled'), tone: 'muted' };
    case 'unavailable':
      return { label: tr('statusStateUnavailable'), tone: 'muted' };
    default:
      return { label: tr('statusNoData'), tone: 'muted' };
  }
}

export function timeSourceLabel(source: string | null | undefined): string {
  switch (source) {
    case 'sntp':
      return tr('statusTimeSourceSntp');
    case 'rtc':
      return tr('statusTimeSourceRtc');
    case 'invalid':
      return tr('statusTimeSourceInvalid');
    default:
      return tr('statusNoData');
  }
}

/* ── Network ────────────────────────────────────────────────────────────── */

export function internetState(network: NetworkStatus | null | undefined): { label: string; tone: Tone } {
  const status = network?.internet?.status ?? null;
  if (status === 'connected') return { label: tr('statusInternetConnected'), tone: 'good' };
  if (status === 'disconnected') return { label: tr('statusInternetDisconnected'), tone: 'warn' };
  if (status === 'not_checked') return { label: tr('statusNotChecked'), tone: 'muted' };
  if (network?.internet_connected === true) return { label: tr('statusInternetConnected'), tone: 'good' };
  if (network?.internet_connected === false) return { label: tr('statusInternetDisconnected'), tone: 'warn' };
  return { label: tr('statusNotChecked'), tone: 'muted' };
}

export function mountedLabel(mounted: boolean | null | undefined): string {
  if (mounted === true) return tr('statusMountedYes');
  if (mounted === false) return tr('statusMountedNo');
  return tr('statusNoData');
}

export function mountedTone(mounted: boolean | null | undefined): Tone {
  if (mounted === true) return 'good';
  if (mounted === false) return 'bad';
  return 'muted';
}

/* ── Capabilities ───────────────────────────────────────────────────────── */

export function configuredCapability(enabled: boolean | null | undefined): { label: string; tone: Tone } {
  if (enabled === true) return { label: tr('statusCapEnabled'), tone: 'neutral' };
  if (enabled === false) return { label: tr('statusCapDisabled'), tone: 'muted' };
  return { label: tr('statusNoData'), tone: 'muted' };
}

/** `verified` is only set by a diagnostic test on the same model/provider. */
export function verifiedCapability(
  configured: boolean | null | undefined,
  verified: boolean | null | undefined,
): { label: string; tone: Tone } {
  if (configured === false) return { label: tr('statusUnsupported'), tone: 'muted' };
  if (verified === true) return { label: tr('statusVerified'), tone: 'good' };
  if (verified === false) return { label: tr('statusVerifyFailed'), tone: 'bad' };
  return { label: tr('statusNeverVerified'), tone: 'neutral' };
}



/* ── LLM request status ─────────────────────────────────────────────────── */

export function requestState(status: LlmRequestStatus | null | undefined): { label: string; tone: Tone } {
  switch (status) {
    case 'success':
      return { label: tr('statusRequestSuccess'), tone: 'good' };
    case 'incomplete':
      return { label: tr('statusRequestIncomplete'), tone: 'warn' };
    case 'cancelled':
      return { label: tr('statusRequestCancelled'), tone: 'muted' };
    case 'timeout':
      return { label: tr('statusRequestTimeout'), tone: 'bad' };
    case 'error':
      return { label: tr('statusRequestError'), tone: 'bad' };
    case 'running':
      return { label: tr('statusRequestRunning'), tone: 'neutral' };
    case 'never':
      return { label: tr('statusRequestNever'), tone: 'muted' };
    default:
      return { label: tr('statusNoData'), tone: 'muted' };
  }
}

/* ── LLM provider identity ──────────────────────────────────────────────── */

const PROVIDER_LABEL_KEYS: Record<string, TKey> = {
  opencode_go: 'llmProviderOpenCodeGo',
  openrouter: 'llmProviderOpenRouter',
  openai: 'llmProviderOpenAi',
  custom: 'llmProviderCustom',
};

/** `provider_identity` is the real provider; `provider` is only a display label. */
export function providerLabel(
  identity: string | null | undefined,
  fallback: string | null | undefined,
): string {
  const key = identity ? PROVIDER_LABEL_KEYS[identity] : undefined;
  if (key) return tr(key);
  const label = (fallback ?? '').trim();
  if (label) return label;
  return tr('statusNoData');
}

/* ── Storage warnings ───────────────────────────────────────────────────── */

export function partitionWarning(label: string, percentText: string, freeText: string): string {
  return tf('statusPartitionWarning', { label, percent: percentText, free: freeText });
}
