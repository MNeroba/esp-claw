/**
 * Form model and conversion for the Automations editor.
 *
 * Kept free of Solid state so the modal component only deals with rendering
 * and the device API. All user input is validated here before a definition is
 * sent to the device.
 */
import type {
  AutomationDefinition,
  AutomationDetail,
  AutomationMisfirePolicy,
  AutomationNotifyPolicy,
  AutomationSchedule,
  AutomationScheduleKind,
  AutomationType,
  AutomationDeliveryChannel,
  AutomationCompareOp,
} from '../../api/client';
import { t, type TKey } from '../../i18n';
import { byteLength, fromLocalDateTimeInput, toLocalDateTimeInput } from '../../utils/automations';

export type IntervalUnit = 'minutes' | 'hours' | 'days';

export const INTERVAL_UNIT_MS: Record<IntervalUnit, number> = {
  minutes: 60_000,
  hours: 3_600_000,
  days: 86_400_000,
};

export const NAME_MAX_BYTES = 95;
export const DESCRIPTION_MAX_BYTES = 191;
export const INSTRUCTION_MAX_BYTES = 16 * 1024;
export const CAPABILITY_MAX_BYTES = 63;
export const INPUT_MAX_BYTES = 511;
export const CRON_MAX_BYTES = 63;
export const CHAT_MAX_BYTES = 95;
export const TOOLS_MAX_BYTES = 255;
export const TIMEOUT_MIN_SECONDS = 1;
export const TIMEOUT_MAX_SECONDS = 3600;
export const TOKEN_BUDGET_MAX = 1_000_000;
export const RETRIES_MAX = 5;
export const DEFAULT_TIMEOUT_SECONDS = 300;
export const DEFAULT_TOKEN_BUDGET = 16_384;
export const COMPARE_OPS: AutomationCompareOp[] = ['gt', 'lt', 'ge', 'le', 'eq', 'ne'];

export type AutomationForm = {
  name: string;
  description: string;
  type: AutomationType;
  instruction: string;
  scheduleKind: AutomationScheduleKind;
  onceAt: string;
  time: string;
  weekdays: number[];
  intervalValue: string;
  intervalUnit: IntervalUnit;
  cron: string;
  startAt: string;
  endAt: string;
  maxRuns: string;
  capability: string;
  inputJson: string;
  channel: AutomationDeliveryChannel;
  chatId: string;
  policy: AutomationNotifyPolicy;
  timeoutSeconds: string;
  tokenBudget: string;
  maxOutputTokens: string;
  maxToolCalls: string;
  maxIterations: string;
  retries: string;
  misfire: AutomationMisfirePolicy;
  compareOp: AutomationCompareOp | '';
  compareThreshold: string;
  comparePath: string;
  tools: string;
  enabled: boolean;
  /** Preserved across edits: the editor does not expose a pause toggle. */
  paused: boolean;
};

export type AutomationFormErrorField =
  | 'name'
  | 'description'
  | 'instruction'
  | 'capability'
  | 'schedule'
  | 'input'
  | 'chat'
  | 'limits'
  | 'maxRuns'
  | 'compare'
  | 'tools';

export type AutomationFormErrors = Partial<Record<AutomationFormErrorField, TKey>>;

export type AutomationBuildResult = {
  definition: Partial<AutomationDefinition> | null;
  errors: AutomationFormErrors;
};

const TIME_PATTERN = /^([01]\d|2[0-3]):[0-5]\d$/;
const INTEGER_PATTERN = /^\d+$/;

export function emptyAutomationForm(): AutomationForm {
  return {
    name: '',
    description: '',
    type: 'agent_task',
    instruction: '',
    scheduleKind: 'daily',
    onceAt: '',
    time: '09:00',
    weekdays: [1],
    intervalValue: '15',
    intervalUnit: 'minutes',
    cron: '',
    startAt: '',
    endAt: '',
    maxRuns: '0',
    capability: '',
    inputJson: '',
    channel: 'web',
    chatId: '',
    policy: 'always',
    timeoutSeconds: String(DEFAULT_TIMEOUT_SECONDS),
    tokenBudget: String(DEFAULT_TOKEN_BUDGET),
    maxOutputTokens: '0',
    maxToolCalls: '0',
    maxIterations: '0',
    retries: '0',
    misfire: 'skip',
    compareOp: '',
    compareThreshold: '',
    comparePath: '',
    tools: '',
    enabled: true,
    paused: false,
  };
}

function prettyInput(input: Record<string, unknown> | undefined): string {
  if (!input || Object.keys(input).length === 0) return '';
  try {
    return JSON.stringify(input, null, 2);
  } catch {
    return '';
  }
}

function numberInput(value: number, fallback = 0): string {
  if (!Number.isFinite(value)) return String(fallback);
  return String(Number(value.toFixed(3)));
}

function intervalToForm(ms: number): { value: string; unit: IntervalUnit } {
  if (!Number.isFinite(ms) || ms <= 0) return { value: '15', unit: 'minutes' };
  if (ms % INTERVAL_UNIT_MS.days === 0) {
    return { value: String(ms / INTERVAL_UNIT_MS.days), unit: 'days' };
  }
  if (ms % INTERVAL_UNIT_MS.hours === 0) {
    return { value: String(ms / INTERVAL_UNIT_MS.hours), unit: 'hours' };
  }
  return { value: numberInput(ms / INTERVAL_UNIT_MS.minutes, 15), unit: 'minutes' };
}

function truncateBytes(value: string, maxBytes: number): string {
  if (byteLength(value) <= maxBytes) return value;
  let result = '';
  for (const character of value) {
    if (byteLength(result + character) > maxBytes) break;
    result += character;
  }
  return result;
}

/** Build editor state from a definition returned by `GET /api/automations?id=`. */
export function formFromDetail(detail: AutomationDetail, copy = false): AutomationForm {
  const schedule = detail.schedule;
  const interval = intervalToForm(schedule.interval_ms);
  const form: AutomationForm = {
    ...emptyAutomationForm(),
    name: copy
      ? truncateBytes(`${detail.name}${t('automationsCopySuffix') as string}`, NAME_MAX_BYTES)
      : detail.name,
    description: detail.description,
    type: detail.type,
    instruction: detail.instruction ?? '',
    scheduleKind: schedule.kind,
    onceAt: toLocalDateTimeInput(schedule.at_ms),
    time: schedule.time || '09:00',
    weekdays: schedule.weekdays?.length ? [...schedule.weekdays] : [1],
    intervalValue: interval.value,
    intervalUnit: interval.unit,
    cron: schedule.cron,
    startAt: toLocalDateTimeInput(schedule.start_at_ms),
    endAt: toLocalDateTimeInput(schedule.end_at_ms),
    maxRuns: String(schedule.max_runs ?? 0),
    capability: detail.capability,
    inputJson: prettyInput(detail.input),
    channel: detail.delivery.channel,
    chatId: detail.delivery.chat_id,
    policy: detail.delivery.policy,
    timeoutSeconds: numberInput(detail.limits.timeout_ms / 1000, DEFAULT_TIMEOUT_SECONDS),
    tokenBudget: String(detail.limits.token_budget ?? DEFAULT_TOKEN_BUDGET),
    maxOutputTokens: String(detail.limits.max_output_tokens ?? 0),
    maxToolCalls: String(detail.limits.max_tool_calls ?? 0),
    maxIterations: String(detail.limits.max_iterations ?? 0),
    retries: String(detail.limits.retries ?? 0),
    misfire: detail.misfire,
    compareOp: COMPARE_OPS.includes(detail.compare.op as AutomationCompareOp)
      ? (detail.compare.op as AutomationCompareOp)
      : '',
    compareThreshold:
      detail.compare.op && Number.isFinite(detail.compare.threshold)
        ? String(detail.compare.threshold)
        : '',
    comparePath: detail.compare.path,
    tools: (detail.tools ?? []).join(', '),
    enabled: detail.enabled,
    paused: copy ? false : detail.paused,
  };
  return form;
}

function parseIntervalMs(form: AutomationForm): number {
  const value = Number.parseFloat(form.intervalValue);
  if (!Number.isFinite(value) || value <= 0) return 0;
  return Math.round(value * INTERVAL_UNIT_MS[form.intervalUnit]);
}

export type ScheduleBuild = { schedule: AutomationSchedule | null; error: TKey | null };

export function buildSchedule(form: AutomationForm): ScheduleBuild {
  const base: AutomationSchedule = {
    kind: form.scheduleKind,
    at_ms: 0,
    time: '',
    weekdays: [],
    interval_ms: 0,
    cron: '',
    start_at_ms: fromLocalDateTimeInput(form.startAt),
    end_at_ms: fromLocalDateTimeInput(form.endAt),
    max_runs: 0,
  };

  switch (form.scheduleKind) {
    case 'once': {
      const at = fromLocalDateTimeInput(form.onceAt);
      if (at <= 0) return { schedule: null, error: 'automationsValidationOnce' };
      base.at_ms = at;
      break;
    }
    case 'daily': {
      if (!TIME_PATTERN.test(form.time)) {
        return { schedule: null, error: 'automationsValidationTime' };
      }
      base.time = form.time;
      break;
    }
    case 'weekly': {
      if (!TIME_PATTERN.test(form.time)) {
        return { schedule: null, error: 'automationsValidationTime' };
      }
      const days = [...new Set(form.weekdays)].filter((day) => day >= 0 && day <= 6).sort();
      if (days.length === 0) {
        return { schedule: null, error: 'automationsValidationWeekdays' };
      }
      base.time = form.time;
      base.weekdays = days;
      break;
    }
    case 'interval': {
      const intervalMs = parseIntervalMs(form);
      if (intervalMs < 1000) {
        return { schedule: null, error: 'automationsValidationInterval' };
      }
      base.interval_ms = intervalMs;
      break;
    }
    case 'cron': {
      const cron = form.cron.trim();
      if (!cron) return { schedule: null, error: 'automationsValidationCron' };
      base.cron = cron;
      break;
    }
    default:
      return { schedule: null, error: 'automationsValidationSchedule' };
  }

  if (base.start_at_ms > 0 && base.end_at_ms > 0 && base.end_at_ms <= base.start_at_ms) {
    return { schedule: null, error: 'automationsValidationWindow' };
  }
  const maxRuns = form.maxRuns.trim();
  if (maxRuns) {
    if (!INTEGER_PATTERN.test(maxRuns)) {
      return { schedule: null, error: 'automationsValidationMaxRuns' };
    }
    base.max_runs = Number.parseInt(maxRuns, 10);
  }
  return { schedule: base, error: null };
}

function parseInputJson(value: string): {
  input: Record<string, unknown> | null;
  error: TKey | null;
} {
  const raw = value.trim();
  if (!raw) return { input: {}, error: null };
  try {
    const parsed: unknown = JSON.parse(raw);
    if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) {
      return { input: null, error: 'automationsValidationInputJson' };
    }
    const object = parsed as Record<string, unknown>;
    if (byteLength(JSON.stringify(object)) > INPUT_MAX_BYTES) {
      return { input: null, error: 'automationsValidationInputLarge' };
    }
    return { input: object, error: null };
  } catch {
    return { input: null, error: 'automationsValidationInputJson' };
  }
}

export function validateAutomationForm(form: AutomationForm): AutomationFormErrors {
  const errors: AutomationFormErrors = {};
  const name = form.name.trim();
  if (!name) {
    errors.name = 'automationsValidationName';
  } else if (byteLength(name) > NAME_MAX_BYTES) {
    errors.name = 'automationsValidationNameLong';
  }
  if (byteLength(form.description) > DESCRIPTION_MAX_BYTES) {
    errors.description = 'automationsValidationDescriptionLong';
  }
  if (byteLength(form.instruction) > INSTRUCTION_MAX_BYTES) {
    errors.instruction = 'automationsValidationInstructionLong';
  } else if (form.type === 'agent_task' && !form.instruction.trim()) {
    errors.instruction = 'automationsValidationInstruction';
  }
  const capability = form.capability.trim();
  if (form.type === 'monitoring' || form.type === 'capability_task') {
    if (!capability) {
      errors.capability = 'automationsValidationCapability';
    } else if (byteLength(capability) > CAPABILITY_MAX_BYTES) {
      errors.capability = 'automationsValidationCapabilityLong';
    }
  } else if (capability && byteLength(capability) > CAPABILITY_MAX_BYTES) {
    errors.capability = 'automationsValidationCapabilityLong';
  }
  if (form.scheduleKind === 'cron' && byteLength(form.cron.trim()) > CRON_MAX_BYTES) {
    errors.schedule = 'automationsValidationCronLong';
  }

  const { error: scheduleError } = buildSchedule(form);
  if (scheduleError) errors.schedule = scheduleError;

  const { error: inputError } = parseInputJson(form.inputJson);
  if (inputError) errors.input = inputError;

  if (form.channel === 'telegram') {
    const chat = form.chatId.trim();
    if (!chat) errors.chat = 'automationsValidationChat';
    else if (byteLength(chat) > CHAT_MAX_BYTES) errors.chat = 'automationsValidationChatLong';
  }

  const timeout = Number.parseFloat(form.timeoutSeconds);
  if (!Number.isFinite(timeout) || timeout < TIMEOUT_MIN_SECONDS || timeout > TIMEOUT_MAX_SECONDS) {
    errors.limits = 'automationsValidationTimeout';
  }
  const tokenBudget = form.tokenBudget.trim();
  if (
    !tokenBudget ||
    !INTEGER_PATTERN.test(tokenBudget) ||
    Number(tokenBudget) > TOKEN_BUDGET_MAX
  ) {
    errors.limits = errors.limits ?? 'automationsValidationTokenBudget';
  }
  const nonNegative = [form.maxOutputTokens, form.maxToolCalls, form.maxIterations];
  if (nonNegative.some((value) => value.trim() === '' || !INTEGER_PATTERN.test(value.trim()))) {
    errors.limits = errors.limits ?? 'automationsValidationLimitRange';
  }
  const retries = form.retries.trim();
  if (!retries || !INTEGER_PATTERN.test(retries) || Number(retries) > RETRIES_MAX) {
    errors.limits = errors.limits ?? 'automationsValidationRetries';
  }

  if (byteLength(form.tools) > TOOLS_MAX_BYTES) errors.tools = 'automationsValidationToolsLong';

  if (form.compareThreshold.trim()) {
    const threshold = Number.parseFloat(form.compareThreshold);
    if (!Number.isFinite(threshold)) errors.compare = 'automationsValidationNumber';
  }
  if (byteLength(form.comparePath) > 63) errors.compare = 'automationsValidationComparePathLong';

  return errors;
}

export function hasFormErrors(errors: AutomationFormErrors): boolean {
  return Object.keys(errors).length > 0;
}

function parseInteger(value: string, fallback = 0): number {
  const parsed = Number.parseInt(value.trim(), 10);
  return Number.isFinite(parsed) && parsed >= 0 ? parsed : fallback;
}

function parseNumber(value: string, fallback = 0): number {
  const parsed = Number.parseFloat(value);
  return Number.isFinite(parsed) ? parsed : fallback;
}

export function automationInstruction(form: AutomationForm): string {
  return form.instruction;
}

/**
 * Convert validated editor state into the JSON definition accepted by the
 * device. Returns `definition: null` when a required piece is missing.
 */
export function buildAutomationDefinition(
  form: AutomationForm,
  options: { id?: string; revision?: number } = {},
): AutomationBuildResult {
  const errors = validateAutomationForm(form);
  const { schedule } = buildSchedule(form);
  const { input } = parseInputJson(form.inputJson);
  if (schedule === null || input === null || hasFormErrors(errors)) {
    return { definition: null, errors };
  }
  const timeoutSeconds = parseNumber(form.timeoutSeconds, DEFAULT_TIMEOUT_SECONDS);
  const definition: Partial<AutomationDefinition> = {
    name: form.name.trim(),
    description: form.description,
    type: form.type,
    enabled: form.enabled,
    paused: form.paused,
    revision: options.revision ?? 1,
    schedule,
    capability: form.capability.trim(),
    input,
    delivery: {
      channel: form.channel,
      chat_id: form.chatId.trim(),
      policy: form.policy,
    },
    limits: {
      timeout_ms: Math.round(timeoutSeconds * 1000),
      token_budget: parseInteger(form.tokenBudget, DEFAULT_TOKEN_BUDGET),
      max_output_tokens: parseInteger(form.maxOutputTokens),
      max_tool_calls: parseInteger(form.maxToolCalls),
      max_iterations: parseInteger(form.maxIterations),
      retries: parseInteger(form.retries),
    },
    misfire: form.misfire,
    compare: {
      op: form.compareOp,
      threshold: parseNumber(form.compareThreshold),
      path: form.comparePath.trim(),
    },
    tools: form.tools
      .split(',')
      .map((tool) => tool.trim())
      .filter(Boolean),
  };
  if (options.id) definition.id = options.id;
  return { definition, errors };
}

/** Minimal definition used by the preview endpoint; no name/instruction needed. */
export function buildPreviewDefinition(form: AutomationForm): Partial<AutomationDefinition> | null {
  const { schedule, error } = buildSchedule(form);
  if (error || !schedule) return null;
  return {
    id: 'preview',
    name: 'preview',
    type: form.type,
    schedule,
  };
}
