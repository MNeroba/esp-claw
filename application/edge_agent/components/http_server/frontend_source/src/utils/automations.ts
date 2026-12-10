/**
 * Locale-aware wording and formatting shared by the Automations page.
 *
 * The device reports raw definitions and epoch-millisecond timestamps. This
 * module is the single place that turns them into human-readable schedule,
 * state and delivery labels for the active UI locale (ru-RU / en-US).
 */
import {
  HttpError,
  type AutomationDeliveryChannel,
  type AutomationExecutionState,
  type AutomationItem,
  type AutomationMisfirePolicy,
  type AutomationWorkerRuntime,
  type AutomationNotifyPolicy,
  type AutomationSchedule,
  type AutomationType,
  type LegacySchedulerEntry,
} from '../api/client';
import { currentLocale, t, tf, type Locale, type TKey } from '../i18n';
import { mutationErrorText } from './mutation';
import { formatDuration } from './format';

const INTL_LOCALES: Record<Locale, string> = { en: 'en-US', ru: 'ru-RU' };

export const AUTOMATION_PLACEHOLDER = '—';

/** Read-only tools accepted by the device automation allowlist. The backend
 *  rejects every other capability id for monitoring and capability tasks. */
export const AUTOMATION_ALLOWED_TOOLS = [
  'web_search',
  'memory_list',
  'get_system_info',
  'time_now',
  'inspect_image',
] as const;

export type AutomationAllowedTool = (typeof AUTOMATION_ALLOWED_TOOLS)[number];

const AUTOMATION_TOOL_KEYS: Record<AutomationAllowedTool, TKey> = {
  web_search: 'automationsToolWebSearch',
  memory_list: 'automationsToolMemoryList',
  get_system_info: 'automationsToolSystemInfo',
  time_now: 'automationsToolTimeNow',
  inspect_image: 'automationsToolInspectImage',
};

export function isAutomationAllowedTool(value: string): value is AutomationAllowedTool {
  return (AUTOMATION_ALLOWED_TOOLS as readonly string[]).includes(value);
}

/** Localized name for a known tool; unknown ids are shown verbatim. */
export function automationToolLabel(value: string): string {
  return isAutomationAllowedTool(value) ? word(AUTOMATION_TOOL_KEYS[value]) : value;
}

const DATE_TIME_SECONDS = new Map<Locale, Intl.DateTimeFormat>();
const DATE_TIME_MINUTES = new Map<Locale, Intl.DateTimeFormat>();
const WEEKDAY_FORMATS = new Map<Locale, Intl.DateTimeFormat>();

/** 2024-01-07 is a Sunday, used to derive localized weekday names. */
const SUNDAY_REFERENCE_MS = Date.UTC(2024, 0, 7, 12, 0, 0);
const DAY_MS = 86_400_000;

function dateTimeSeconds(): Intl.DateTimeFormat {
  const locale = currentLocale();
  let format = DATE_TIME_SECONDS.get(locale);
  if (!format) {
    format = new Intl.DateTimeFormat(INTL_LOCALES[locale], {
      dateStyle: 'short',
      timeStyle: 'medium',
    });
    DATE_TIME_SECONDS.set(locale, format);
  }
  return format;
}

function dateTimeMinutes(): Intl.DateTimeFormat {
  const locale = currentLocale();
  let format = DATE_TIME_MINUTES.get(locale);
  if (!format) {
    format = new Intl.DateTimeFormat(INTL_LOCALES[locale], {
      dateStyle: 'short',
      timeStyle: 'short',
    });
    DATE_TIME_MINUTES.set(locale, format);
  }
  return format;
}

function weekdayFormat(): Intl.DateTimeFormat {
  const locale = currentLocale();
  let format = WEEKDAY_FORMATS.get(locale);
  if (!format) {
    format = new Intl.DateTimeFormat(INTL_LOCALES[locale], {
      weekday: 'short',
      timeZone: 'UTC',
    });
    WEEKDAY_FORMATS.set(locale, format);
  }
  return format;
}

function word(key: TKey): string {
  return (t(key) as string | undefined) ?? key;
}

function finite(value: number | null | undefined): value is number {
  return value !== null && value !== undefined && Number.isFinite(value);
}

/** Localized short date + time. Epoch milliseconds; `0` means "not scheduled". */
export function formatDateTimeMs(ms: number | null | undefined, seconds = true): string {
  if (!finite(ms) || ms <= 0) return AUTOMATION_PLACEHOLDER;
  const date = new Date(ms);
  if (Number.isNaN(date.getTime())) return AUTOMATION_PLACEHOLDER;
  return (seconds ? dateTimeSeconds() : dateTimeMinutes()).format(date);
}

/** IANA name of the browser timezone, used only for an explanatory note. */
export function browserTimeZone(): string {
  try {
    return Intl.DateTimeFormat().resolvedOptions().timeZone || 'UTC';
  } catch {
    return 'UTC';
  }
}

/** `datetime-local` input value in the user's local timezone. */
export function toLocalDateTimeInput(ms: number | null | undefined): string {
  if (!finite(ms) || ms <= 0) return '';
  const date = new Date(ms);
  if (Number.isNaN(date.getTime())) return '';
  const pad = (value: number) => String(value).padStart(2, '0');
  return `${date.getFullYear()}-${pad(date.getMonth() + 1)}-${pad(date.getDate())}T${pad(date.getHours())}:${pad(date.getMinutes())}`;
}

/** Parse a `datetime-local` value; returns 0 for empty/invalid input. */
export function fromLocalDateTimeInput(value: string): number {
  if (!value) return 0;
  const parsed = new Date(value).getTime();
  return Number.isFinite(parsed) ? parsed : 0;
}

export function weekdayLabel(day: number): string {
  if (!Number.isInteger(day) || day < 0 || day > 6) return AUTOMATION_PLACEHOLDER;
  return weekdayFormat().format(new Date(SUNDAY_REFERENCE_MS + day * DAY_MS));
}

export function weekdayLabels(days: number[]): string {
  const valid = [...new Set(days.filter((day) => Number.isInteger(day) && day >= 0 && day <= 6))];
  if (valid.length === 0) return AUTOMATION_PLACEHOLDER;
  return valid
    .sort((a, b) => a - b)
    .map(weekdayLabel)
    .join(', ');
}

export function formatSchedule(schedule: AutomationSchedule | null | undefined): string {
  if (!schedule) return word('automationsScheduleNotSet');
  switch (schedule.kind) {
    case 'once':
      return tf('automationsScheduleOnceAt', {
        time: formatDateTimeMs(schedule.at_ms, false),
      });
    case 'daily':
      return tf('automationsScheduleDailyAt', {
        time: schedule.time || AUTOMATION_PLACEHOLDER,
      });
    case 'weekly':
      return tf('automationsScheduleWeeklyAt', {
        days: weekdayLabels(schedule.weekdays ?? []),
        time: schedule.time || AUTOMATION_PLACEHOLDER,
      });
    case 'interval':
      return tf('automationsScheduleEvery', {
        duration:
          schedule.interval_ms >= 1000
            ? formatDuration(schedule.interval_ms)
            : AUTOMATION_PLACEHOLDER,
      });
    case 'cron':
      return tf('automationsScheduleCronExpr', {
        cron: schedule.cron || AUTOMATION_PLACEHOLDER,
      });
    default:
      return word('automationsScheduleNotSet');
  }
}

export function formatLegacySchedule(entry: LegacySchedulerEntry): string {
  if (entry.kind === 'cron') {
    return tf('automationsScheduleCronExpr', { cron: entry.cron_expr || AUTOMATION_PLACEHOLDER });
  }
  if (entry.kind === 'interval') {
    return tf('automationsScheduleEvery', {
      duration:
        entry.interval_ms >= 1000 ? formatDuration(entry.interval_ms) : AUTOMATION_PLACEHOLDER,
    });
  }
  return tf('automationsScheduleOnceAt', {
    time: formatDateTimeMs(entry.start_at_ms, false),
  });
}

export function automationTypeKey(type: AutomationType): TKey {
  switch (type) {
    case 'reminder':
      return 'automationsTypeReminder';
    case 'monitoring':
      return 'automationsTypeMonitoring';
    case 'capability_task':
      return 'automationsTypeCapabilityTask';
    case 'agent_task':
    default:
      return 'automationsTypeAgentTask';
  }
}

export function automationTypeLabel(type: AutomationType): string {
  return word(automationTypeKey(type));
}

export function scheduleKindKey(kind: AutomationSchedule['kind']): TKey {
  switch (kind) {
    case 'once':
      return 'automationsScheduleOnce';
    case 'daily':
      return 'automationsScheduleDaily';
    case 'weekly':
      return 'automationsScheduleWeekly';
    case 'interval':
      return 'automationsScheduleInterval';
    case 'cron':
    default:
      return 'automationsScheduleCron';
  }
}

export function scheduleKindLabel(kind: AutomationSchedule['kind']): string {
  return word(scheduleKindKey(kind));
}

export function deliveryChannelLabel(channel: AutomationDeliveryChannel): string {
  switch (channel) {
    case 'telegram':
      return word('automationsChannelTelegram');
    case 'none':
      return word('automationsChannelNone');
    case 'web':
    default:
      return word('automationsChannelWeb');
  }
}

export function notifyPolicyLabel(policy: AutomationNotifyPolicy): string {
  switch (policy) {
    case 'on_change':
      return word('automationsPolicyOnChange');
    case 'on_error':
      return word('automationsPolicyOnError');
    case 'never':
      return word('automationsPolicyNever');
    case 'always':
    default:
      return word('automationsPolicyAlways');
  }
}

export function misfirePolicyLabel(policy: AutomationMisfirePolicy): string {
  return word(policy === 'run_once' ? 'automationsMisfireRunOnce' : 'automationsMisfireSkip');
}

export type DefinitionState = 'enabled' | 'disabled' | 'paused';

/** One-shot tasks that the scheduler has already completed. They stay
 *  enabled in storage but must not count as active or scheduled. */
export function isCompletedOnce(item: AutomationItem): boolean {
  return item.schedule.kind === 'once' && item.scheduler_status === 3;
}

/** Definition state is independent from the last execution and delivery. */
export function definitionState(item: AutomationItem): DefinitionState {
  if (item.paused) return 'paused';
  if (!item.enabled) return 'disabled';
  return 'enabled';
}

export function definitionStateKey(state: DefinitionState): TKey {
  switch (state) {
    case 'paused':
      return 'automationsStatusPaused';
    case 'disabled':
      return 'automationsStatusDisabled';
    case 'enabled':
    default:
      return 'automationsStatusEnabled';
  }
}

export function definitionStateLabel(state: DefinitionState): string {
  return word(definitionStateKey(state));
}

/** Execution state for the current run or the last finished run. */
export type TaskExecutionState = AutomationExecutionState | 'scheduled';

export type TaskExecutionView = {
  state: TaskExecutionState;
  active: boolean;
  queued: boolean;
};

export function taskExecution(
  item: AutomationItem,
  runtime?: AutomationWorkerRuntime | null,
): TaskExecutionView {
  if (runtime?.active?.automation_id === item.id) {
    return { state: 'running', active: true, queued: false };
  }
  if (runtime?.queue?.some((entry) => entry.automation_id === item.id)) {
    return { state: 'queued', active: true, queued: true };
  }
  const state = item.last_execution?.state;
  if (state) return { state, active: state === 'running' || state === 'queued', queued: state === 'queued' };
  return { state: 'scheduled', active: false, queued: false };
}

export function taskExecutionStateKey(state: TaskExecutionState): TKey {
  return state === 'scheduled' ? 'automationsStatusScheduled' : executionStateKey(state);
}

export function taskExecutionStateLabel(state: TaskExecutionState): string {
  return state === 'scheduled' ? word('automationsStatusScheduled') : executionStateLabel(state);
}

export type TaskStateFilter =
  | 'all'
  | 'active'
  | 'scheduled'
  | 'running'
  | 'queued'
  | 'paused'
  | 'failed'
  | 'disabled'
  | 'completed';

export function taskMatchesState(
  item: AutomationItem,
  filter: TaskStateFilter,
  runtime?: AutomationWorkerRuntime | null,
): boolean {
  const definition = definitionState(item);
  const completed = isCompletedOnce(item);
  const execution = taskExecution(item, runtime).state;

  switch (filter) {
    case 'active':
      return definition === 'enabled' && !completed;
    case 'scheduled':
      return definition === 'enabled' && !completed && (item.next_ms ?? 0) > 0;
    case 'running':
      return execution === 'running';
    case 'queued':
      return execution === 'queued';
    case 'paused':
      return definition === 'paused';
    case 'failed':
      return execution === 'failed' || execution === 'timeout';
    case 'disabled':
      return definition === 'disabled';
    case 'completed':
      return completed;
    case 'all':
    default:
      return true;
  }
}

export function executionStateKey(state: AutomationExecutionState): TKey {
  switch (state) {
    case 'running':
      return 'automationsHistoryStateRunning';
    case 'success':
      return 'automationsHistoryStateSuccess';
    case 'no_changes':
      return 'automationsHistoryStateNoChanges';
    case 'failed':
      return 'automationsHistoryStateFailed';
    case 'timeout':
      return 'automationsHistoryStateTimeout';
    case 'cancelled':
      return 'automationsHistoryStateCancelled';
    case 'skipped':
      return 'automationsHistoryStateSkipped';
    case 'interrupted':
      return 'automationsHistoryStateInterrupted';
    case 'delivery_failed':
      return 'automationsHistoryStateDeliveryFailed';
    case 'queued':
    default:
      return 'automationsHistoryStateQueued';
  }
}

export function executionStateLabel(state: AutomationExecutionState): string {
  return word(executionStateKey(state));
}

/** Compact wording for table badges and mobile cards; the long form stays in
 *  the execution history and detail modal. */
export function executionStateShortKey(state: AutomationExecutionState): TKey {
  switch (state) {
    case 'success':
      return 'automationsShortSuccess';
    case 'no_changes':
      return 'automationsShortNoChanges';
    case 'failed':
    case 'delivery_failed':
      return 'automationsShortFailed';
    case 'timeout':
      return 'automationsShortTimeout';
    case 'cancelled':
      return 'automationsShortCancelled';
    case 'skipped':
      return 'automationsShortSkipped';
    case 'interrupted':
      return 'automationsShortInterrupted';
    case 'running':
      return 'automationsStatusRunning';
    case 'queued':
    default:
      return 'automationsHistoryStateQueued';
  }
}

export function executionStateShortLabel(state: AutomationExecutionState): string {
  return word(executionStateShortKey(state));
}

export function isActiveExecution(state: AutomationExecutionState): boolean {
  return state === 'queued' || state === 'running';
}

/** A finished run whose result could not reach the requested channel. This is
 *  a delivery warning, never a failed execution. */
export function isDeliveryWarning(state: AutomationExecutionState, delivery: string): boolean {
  if (state !== 'success' && state !== 'no_changes') return false;
  return delivery === 'failed' || delivery === 'not_sent' ||
    delivery === 'unknown' || delivery === 'unavailable';
}

/** Delivery machine state stored in execution history. */
export function deliveryStateLabel(value: string): string {
  switch (value) {
    case 'pending':
      return word('automationsDeliveryPending');
    case 'sending':
      return word('automationsDeliverySending');
    case 'delivered':
      return word('automationsDeliveryDelivered');
    case 'stored':
      return word('automationsDeliveryStored');
    case 'skipped':
      return word('automationsDeliverySkipped');
    case 'failed':
      return word('automationsDeliveryFailed');
    case 'not_sent':
      return word('automationsDeliveryNotSent');
    case 'unknown':
      return word('automationsDeliveryUnknown');
    case 'unavailable':
      return word('automationsDeliveryUnavailable');
    default:
      return value || AUTOMATION_PLACEHOLDER;
  }
}

export function legacyStatusLabel(status: string): string {
  switch (status) {
    case 'scheduled':
      return word('automationsStatusScheduled');
    case 'paused':
      return word('automationsStatusPaused');
    case 'running':
      return word('automationsStatusRunning');
    case 'completed':
      return word('automationsStatusCompleted');
    case 'error':
      return word('automationsStatusError');
    case 'disabled':
      return word('automationsStatusDisabled');
    case 'unknown':
    default:
      return status && status !== 'unknown' ? status : word('automationsStatusUnknown');
  }
}

export function booleanLabel(value: boolean): string {
  return word(value ? 'automationsYes' : 'automationsNo');
}

/** UTF-8 size, matching the device-side `strlen()` limits. */
export function byteLength(value: string): number {
  return new TextEncoder().encode(value).length;
}

/** Human-readable error from the API. Keeps the raw device code visible. */
export function automationErrorText(error: unknown, fallback: string): string {
  if (error instanceof HttpError) return error.message || fallback;
  if (error instanceof Error) return mutationErrorText(error, fallback);
  return fallback;
}

/** A 409 on PUT means the definition changed on the device. */
export function automationSaveErrorText(error: unknown, fallback: string): string {
  if (error instanceof HttpError && error.status === 409) {
    return `${word('automationsConflict')} (${error.message})`;
  }
  return automationErrorText(error, fallback);
}

/** Action errors have context-specific meanings for 409/404. */
export function automationActionErrorText(
  error: unknown,
  action: 'run' | 'cancel' | 'other',
  fallback: string,
): string {
  if (error instanceof HttpError) {
    if (error.status === 409 && action === 'run') return word('automationsRunBusy');
    if (error.status === 404 && action === 'cancel') return word('automationsExecutionNotFound');
  }
  return automationErrorText(error, fallback);
}

/** Draft actions answer 409 when the draft was used/expired and 404 when it is
 *  missing; both mean the card should disappear from the inbox. */
export function automationDraftActionErrorText(error: unknown, fallback: string): string {
  if (error instanceof HttpError) {
    if (error.status === 409) return word('automationsDraftExpired');
    if (error.status === 404) return word('automationsDraftMissing');
  }
  return automationErrorText(error, fallback);
}

/** A draft card is no longer actionable after these statuses. */
export function isDraftGone(error: unknown): boolean {
  return error instanceof HttpError && (error.status === 409 || error.status === 404);
}

/** Long identifiers in tables: keep the head and tail, never break layout. */
export function shortenId(value: string, head = 12, tail = 6): string {
  if (value.length <= head + tail + 1) return value;
  return `${value.slice(0, head)}…${value.slice(-tail)}`;
}
