import { hmac } from '@noble/hashes/hmac.js';
import { pbkdf2 } from '@noble/hashes/pbkdf2.js';
import { sha256 } from '@noble/hashes/sha2.js';
import { bytesToHex, hexToBytes } from '@noble/hashes/utils.js';

import { downloadFolderArchive } from './folderArchive';
import {
  reconcileMutation,
  reconcileUnidentifiableCreate,
  type ReadbackVerdict,
} from './mutation';

export type AppConfig = {
  wifi_ssid: string;
  wifi_password: string;
  ap_ssid: string;
  ap_password: string;
  ap_behavior: string;
  llm_api_key: string;
  llm_backend_type: string;
  llm_endpoint_provider: string;
  llm_model: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_timeout_ms: string;
  llm_max_tokens: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort: string;
  llm_supports_tools: string;
  llm_supports_vision: string;
  llm_image_remote_url_only: string;
  image_quality: string;
  image_auto_optimize: string;
  tg_bot_token: string;
  tg_admin_user_id: string;
  tg_send_reasoning: string;
  tg_language: string;
  tg_live_progress: string;
  tg_notifications: string;
  tg_quick_actions: string;
  tg_auto_register: string;
  session_retention_days: string;
  memory_mode: string;
  auto_compaction: string;
  context_target_tokens: string;
  recent_messages: string;
  summary_budget: string;
  search_brave_key: string;
  search_provider: string;
  search_tavily_key: string;
  search_http_allowlist: string;
  enabled_cap_groups: string;
  llm_visible_cap_groups: string;
  enabled_lua_modules: string;
  time_timezone: string;
  led_indicator: string;
  mcp_policy: string;
};

/** Server-side configuration groups (must stay in sync with
 * the field table in app_config/app_config_validate.c). */
export type ConfigGroup = 'wifi' | 'llm' | 'im' | 'search' | 'capabilities' | 'skills' | 'time' | 'memory' | 'indicator' | 'mcp';

export const GROUP_FIELDS: Record<ConfigGroup, (keyof AppConfig)[]> = {
  wifi: ['wifi_ssid', 'wifi_password', 'ap_ssid', 'ap_password', 'ap_behavior'],
  llm: [
    'llm_api_key',
    'llm_backend_type',
    'llm_endpoint_provider',
    'llm_model',
    'llm_base_url',
    'llm_auth_type',
    'llm_timeout_ms',
    'llm_max_tokens',
    'llm_default_image_max_bytes',
    'llm_max_tokens_field',
    'llm_reasoning_effort',
    'llm_supports_tools',
    'llm_supports_vision',
    'llm_image_remote_url_only',
    'image_quality',
    'image_auto_optimize',
  ],
  im: [
    'tg_bot_token',
    'tg_admin_user_id',
    'tg_send_reasoning',
    'tg_language',
    'tg_live_progress',
    'tg_notifications',
    'tg_quick_actions',
    'tg_auto_register',
    'session_retention_days',
  ],
  search: [
    'search_provider',
    'search_brave_key',
    'search_tavily_key',
    'search_http_allowlist',
  ],
  capabilities: ['enabled_cap_groups', 'llm_visible_cap_groups'],
  skills: ['enabled_lua_modules'],
  memory: [
    'memory_mode',
    'auto_compaction',
    'context_target_tokens',
    'recent_messages',
    'summary_budget',
  ],
  time: ['time_timezone'],
  indicator: ['led_indicator'],
  mcp: ['mcp_policy'],
};

/** Sensitive NVS fields masked on GET (must stay in sync with
 * HTTP_SERVER_SECRET_CONFIG_FIELDS in http_server_secrets.h). */
export const SECRET_CONFIG_FIELDS: readonly (keyof AppConfig)[] = [
  'wifi_password',
  'ap_password',
  'llm_api_key',
  'tg_bot_token',
  'search_brave_key',
  'search_tavily_key',
];

/** Build a partial-write patch containing only keys whose values differ
 * from the baseline. Unchanged secrets are omitted so masked GET values
 * are never written back to NVS. */
export function diffConfigPatch(
  current: Partial<AppConfig>,
  baseline: Partial<AppConfig>,
): Partial<AppConfig> {
  const patch: Partial<AppConfig> = {};
  for (const key of Object.keys(current) as (keyof AppConfig)[]) {
    const next = current[key] ?? '';
    const prev = baseline[key] ?? '';
    if (next !== prev) {
      patch[key] = next;
    }
  }
  return patch;
}

export function blankConfig(): Partial<AppConfig> {
  return {};
}

/* ── /api/status (schema v2, see docs/development/status-api-schema.md) ──────
 * Every field except the legacy v1 root fields is optional: older firmware
 * omits them and `null` always means "unknown", never zero. The UI must never
 * require a v2 field to render. */

export type StatusLevel = 'ok' | 'warning' | 'critical';

export type StatusSnapshot = {
  captured_uptime_ms?: number | null;
  captured_unix_seconds?: number | null;
  age_ms?: number | null;
  stale?: boolean | null;
  sample_interval_ms?: number | null;
};

export type MemoryMetrics = {
  heap_registered_bytes?: number | null;
  total_bytes?: number | null;
  used_bytes?: number | null;
  free_bytes?: number | null;
  minimum_free_bytes?: number | null;
  largest_free_block_bytes?: number | null;
  used_percent?: number | null;
  fragmentation_percent?: number | null;
  fragmentation_estimate?: boolean | null;
  fragmentation_warning?: boolean | null;
  outside_heap_bytes?: number | null;
};

export type PsramMetrics = MemoryMetrics & {
  available?: boolean | null;
  physical_total_bytes?: number | null;
};

export type ProcessorLoad = {
  available?: boolean | null;
  source?: string | null;
  average_percent?: number | null;
  cores?: (number | null)[] | null;
};

export type ProcessorStatus = {
  frequency_mhz?: number | null;
  task_count?: number | null;
  temperature_celsius?: number | null;
  core_load_percent?: (number | null)[] | null;
  load_percent?: number | null;
  load?: ProcessorLoad | null;
  tasks?: unknown;
};

/** Used/limit pair shared by the OTA and system partition blocks. */
export type PartitionUsage = {
  label?: string | null;
  size_bytes?: number | null;
  used_bytes?: number | null;
  free_bytes?: number | null;
  used_percent?: number | null;
  status?: StatusLevel | null;
  read_only?: boolean;
  volume_total_bytes?: number | null;
  volume_free_bytes?: number | null;
};

export type NvsPartitionUsage = {
  used_entries?: number | null;
  available_entries?: number | null;
  total_entries?: number | null;
  used_percent?: number | null;
};

export type StoragePartition = {
  label: string;
  type?: number | null;
  subtype?: number | null;
  size_bytes?: number | null;
  used_bytes?: number | null;
  free_bytes?: number | null;
  used_percent?: number | null;
  status?: StatusLevel | null;
  kind?: 'app' | 'bootloader' | 'partition_table' | 'filesystem' | 'data' | null;
  volume_total_bytes?: number | null;
  volume_free_bytes?: number | null;
  read_only?: boolean;
  reserved?: boolean;
  active?: boolean | null;
  /** A cached image verification result, not a rollback guarantee. */
  image_verified?: boolean | null;
  image_version?: string | null;
  nvs?: NvsPartitionUsage | null;
};

export type FilesystemStatus = {
  type?: string | null;
  path?: string | null;
  mounted?: boolean | null;
  total_bytes?: number | null;
  used_bytes?: number | null;
  free_bytes?: number | null;
  used_percent?: number | null;
  status?: StatusLevel | null;
  agent_memory_files_bytes?: number | null;
  conversation_history_bytes?: number | null;
};

export type StorageStatus = {
  flash_total_bytes?: number | null;
  app_partition_bytes?: number | null;
  app_partition_label?: string | null;
  firmware_image_bytes?: number | null;
  ota?: PartitionUsage | null;
  system_partition?: PartitionUsage | null;
  filesystem?: FilesystemStatus | null;
  partitions?: StoragePartition[] | null;
};

export type InternetState = 'not_checked' | 'connected' | 'disconnected';

export type NetworkStatus = {
  wifi_connected?: boolean | null;
  ssid?: string | null;
  ip?: string | null;
  mac?: string | null;
  gateway?: string | null;
  dns?: string | null;
  netmask?: string | null;
  rssi_dbm?: number | null;
  signal_quality_percent?: number | null;
  channel?: number | null;
  band?: string | null;
  standard?: string | null;
  reconnect_count?: number | null;
  internet_connected?: boolean | null;
  internet?: { status?: InternetState | null; checked_unix_seconds?: number | null } | null;
  ap_active?: boolean | null;
  ap_ssid?: string | null;
  ap_ip?: string | null;
};

export type LlmRequestStatus =
  | 'success'
  | 'incomplete'
  | 'cancelled'
  | 'timeout'
  | 'error'
  | 'never'
  | 'running'
  | 'unavailable';

export type LlmCapabilitySet = { tools?: boolean | null; vision?: boolean | null };

export type LlmCapabilities = {
  configured?: LlmCapabilitySet | null;
  verified?: LlmCapabilitySet | null;
  verified_at_unix_seconds?: number | null;
  verified_model?: string | null;
  verified_provider_identity?: string | null;
};

export type LlmLastRequest = {
  status?: LlmRequestStatus | null;
  finish_reason?: string | null;
  incomplete?: boolean | null;
  duration_ms?: number | null;
  psram_free_before_bytes?: number | null;
  psram_free_after_bytes?: number | null;
  psram_largest_free_block_bytes?: number | null;
};

export type LlmTokenStats = {
  input_total?: number | null;
  output_total?: number | null;
  reasoning_total?: number | null;
  cached_input_total?: number | null;
  total?: number | null;
  last_input?: number | null;
  last_output?: number | null;
  last_reasoning?: number | null;
  last_cached_input?: number | null;
};

export type LlmCost = {
  available?: boolean | null;
  last_usd?: number | null;
  total_usd?: number | null;
};

export type LlmStatisticsBucket = {
  success_count?: number | null;
  failure_count?: number | null;
  input_tokens_total?: number | null;
  output_tokens_total?: number | null;
  reasoning_tokens_total?: number | null;
  cached_input_tokens_total?: number | null;
  all_tokens_total?: number | null;
  average_duration_ms?: number | null;
  total_cost_usd?: number | null;
};

export type LlmStatistics = {
  production?: LlmStatisticsBucket | null;
  diagnostics?: LlmStatisticsBucket | null;
};

export type LlmStatus = {
  provider?: string | null;
  provider_identity?: string | null;
  endpoint_provider?: string | null;
  model?: string | null;
  backend_type?: string | null;
  supports_tools?: boolean | null;
  supports_vision?: boolean | null;
  capabilities?: LlmCapabilities | null;
  last_request_status?: LlmRequestStatus | null;
  last_request?: LlmLastRequest | null;
  last_success_unix_seconds?: number | null;
  last_duration_ms?: number | null;
  average_duration_ms?: number | null;
  success_count?: number | null;
  failure_count?: number | null;
  incomplete_count?: number | null;
  cancelled_count?: number | null;
  timeout_count?: number | null;
  last_error?: string | null;
  tokens?: LlmTokenStats | null;
  cost?: LlmCost | null;
  statistics?: LlmStatistics | null;
};

export type MemoryHealth = {
  state?: 'ok' | 'degraded' | 'unknown' | string | null;
  last_error?: string | null;
  failure_count?: number | null;
  detail?: string | null;
};

export type AgentStatus = {
  model?: string | null;
  state?: string | null;
  active_sessions?: number | null;
  messages_processed?: number | null;
  tool_calls?: number | null;
  successful_operations?: number | null;
  failed_operations?: number | null;
  registered_tools?: number | null;
  registered_skills?: number | null;
  queue_size?: number | null;
  scheduled_tasks?: number | null;
  memory_status?: string | null;
  memory_health?: MemoryHealth | null;
};

export type ServiceState = 'running' | 'idle' | 'disabled' | 'error' | 'unavailable';

export type ServiceInfo = {
  name: string;
  id?: string | null;
  compiled?: boolean | null;
  configured?: boolean | null;
  state?: ServiceState | string | null;
  /** Legacy v1 field: capitalized `state`. */
  status?: string | null;
};

export type IndicatorStatus = {
  supported?: boolean;
  owned?: boolean;
  phase?: string | null;
  result?: string | null;
  /** Last successfully written, brightness-scaled RGB; null if unknown/released. */
  rgb?: number | null;
};

export type DeviceStatus = {
  status_indicator?: IndicatorStatus | null;
  board?: string | null;
  soc?: string | null;
  chip_revision?: number | null;
  cores?: number | null;
  cpu_frequency_mhz?: number | null;
  firmware_version?: string | null;
  git_version?: string | null;
  git_commit?: string | null;
  git_dirty?: boolean | null;
  build_id?: string | null;
  build_date?: string | null;
  idf_version?: string | null;
  uptime_seconds?: number | null;
  reset_reason?: string | null;
  system_time_unix?: number | null;
  ntp_status?: string | null;
  time?: {
    system_unix_seconds?: number | null;
    valid?: boolean | null;
    source?: string | null;
    ntp?: {
      enabled?: boolean | null;
      status?: string | null;
      last_sync_unix_seconds?: number | null;
    } | null;
  } | null;
};

export type StatusInfo = {
  schema_version?: number | null;
  boot_id?: string | null;
  snapshot?: StatusSnapshot | null;
  report?: { redacted?: boolean | null } | null;
  /* legacy v1 root fields */
  wifi_connected?: boolean | null;
  ip?: string | null;
  ap_active?: boolean | null;
  ap_ssid?: string | null;
  ap_ip?: string | null;
  wifi_mode?: string | null;
  storage_base_path?: string | null;
  updated_uptime_ms?: number | null;
  updated_unix_seconds?: number | null;
  /* sections */
  device?: DeviceStatus | null;
  memory?: { internal_ram?: MemoryMetrics | null; psram?: PsramMetrics | null } | null;
  processor?: ProcessorStatus | null;
  storage?: StorageStatus | null;
  network?: NetworkStatus | null;
  llm?: LlmStatus | null;
  agent?: AgentStatus | null;
  services?: ServiceInfo[] | null;
  profiling?: unknown;
};

export type LlmTestConfig = Pick<AppConfig,
  | 'llm_api_key'
  | 'llm_backend_type'
  | 'llm_endpoint_provider'
  | 'llm_model'
  | 'llm_base_url'
  | 'llm_auth_type'
  | 'llm_timeout_ms'
  | 'llm_max_tokens'
  | 'llm_default_image_max_bytes'
  | 'llm_max_tokens_field'
  | 'llm_reasoning_effort'
  | 'llm_supports_tools'
  | 'llm_supports_vision'
  | 'llm_image_remote_url_only'
>;

export type LlmTestKind = 'connection' | 'tools' | 'vision';

export type LlmTestStatus =
  | 'queued'
  | 'running'
  | 'completed'
  | 'cancelled'
  | 'timeout'
  | 'error';

export type LlmTestStageStatus = 'passed' | 'failed' | 'skipped';

export type LlmTestStage = {
  id: string;
  status: LlmTestStageStatus;
  message?: string | null;
};

export type LlmTestResult = {
  job_id: number;
  status: LlmTestStatus;
  done: boolean;
  ok?: boolean | null;
  check: LlmTestKind;
  message?: string | null;
  stages?: LlmTestStage[] | null;
  duration_ms?: number | null;
  provider_identity?: string | null;
  model?: string | null;
  prompt_tokens?: number | null;
  completion_tokens?: number | null;
  reasoning_tokens?: number | null;
  total_tokens?: number | null;
  cost_usd?: number | null;
  psram_free_before_bytes?: number | null;
  psram_free_after_bytes?: number | null;
  psram_largest_free_block_bytes?: number | null;
};

/** Terminal states stop the polling loop. */
export function isLlmTestTerminal(result: LlmTestResult | null | undefined): boolean {
  if (!result) return false;
  if (result.done) return true;
  return (
    result.status === 'completed' ||
    result.status === 'cancelled' ||
    result.status === 'timeout' ||
    result.status === 'error'
  );
}

export type AuthStatus = { configured: boolean; authenticated: boolean };
type AuthChallenge = { challenge: string; salt: string; iterations: number };

export function fetchAuthStatus() {
  return request<AuthStatus>('/api/auth/status', undefined, 'Could not check administrator login');
}

export function createAdminPassword(password: string, confirmation: string) {
  return request<{ ok: boolean }>('/api/auth/setup', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ password, confirmation }),
  }, 'Could not create administrator password');
}

async function derivePasswordVerifier(password: string, salt: Uint8Array, iterations: number) {
  const passwordBytes = new TextEncoder().encode(password);
  try {
    if (window.isSecureContext && window.crypto?.subtle) {
      const saltBytes = new Uint8Array(salt.length);
      saltBytes.set(salt);
      const key = await window.crypto.subtle.importKey('raw', passwordBytes, 'PBKDF2', false, [
        'deriveBits',
      ]);
      const verifier = await window.crypto.subtle.deriveBits(
        { name: 'PBKDF2', hash: 'SHA-256', salt: saltBytes.buffer, iterations },
        key,
        256,
      );
      saltBytes.fill(0);
      return new Uint8Array(verifier);
    }

    // The device UI is often opened over plain HTTP, where Web Crypto is unavailable.
    return pbkdf2(sha256, passwordBytes, salt, { c: iterations, dkLen: 32 });
  } finally {
    passwordBytes.fill(0);
  }
}

export async function loginAdmin(password: string) {
  const challenge = await request<AuthChallenge>(
    '/api/auth/challenge',
    undefined,
    'Could not start administrator sign in',
  );
  const salt = hexToBytes(challenge.salt);
  const nonce = hexToBytes(challenge.challenge);
  let verifier: Uint8Array | undefined;
  let proofHex = '';
  try {
    verifier = await derivePasswordVerifier(password, salt, challenge.iterations);
    proofHex = bytesToHex(hmac(sha256, verifier, nonce));
  } finally {
    salt.fill(0);
    nonce.fill(0);
    verifier?.fill(0);
  }

  return request<{ ok: boolean }>('/api/auth/login', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ challenge: challenge.challenge, proof: proofHex }),
  }, 'Could not sign in');
}

export function logoutAdmin() {
  return request<{ ok: boolean }>('/api/auth/logout', { method: 'POST' }, 'Could not sign out');
}

export type CapabilityItem = {
  group_id: string;
  display_name: string;
  default_llm_visible: boolean;
  /** Optional tool-level identifiers. Current firmware reports capability
   * groups only, but a tool catalog may expose the same items under one of
   * these keys; callers must stay tolerant of both shapes. */
  id?: string;
  tool_id?: string;
  capability_id?: string;
  name?: string;
};

export type LuaModuleItem = {
  module_id: string;
  display_name: string;
};

export type FileEntry = {
  name: string;
  path: string;
  is_dir: boolean;
  size: number;
  /** False for a corrupted/inaccessible directory slot. */
  accessible?: boolean;
  invalid_name?: boolean;
  /** The VFS replaced an unrepresentable name with '?' or U+FFFD. */
  encoding_lossy?: boolean;
  /** Raw bytes of a name that is not valid UTF-8, space-separated hex. */
  name_hex?: string;
  /** Optional server version token used by the folder export change detector. */
  etag?: string;
  /** Optional POSIX modification time in seconds, when the server provides it. */
  mtime?: number;
  /** Optional SHA-256 hex digest used by bounded folder-export verification. */
  sha256?: string;
  error?: 'invalid_name' | 'stat_failed' | string;
};

/** Error carrying the HTTP status so callers can classify conflicts. */
export class HttpError extends Error {
  readonly status: number;

  constructor(message: string, status: number) {
    super(message);
    this.name = 'HttpError';
    this.status = status;
  }
}

async function parseError(response: Response, fallback: string): Promise<Error> {
  let text = '';
  try {
    text = await response.text();
  } catch {
    /* ignore */
  }
  if (text) {
    try {
      const parsed = JSON.parse(text);
      if (parsed && typeof parsed === 'object' && typeof parsed.error === 'string') {
        return new HttpError(parsed.error, response.status);
      }
    } catch {
      /* not JSON, return plain text */
    }
    return new HttpError(text, response.status);
  }
  return new HttpError(fallback, response.status);
}

const DEFAULT_REQUEST_TIMEOUT_MS = 60_000;

async function request<T>(
  url: string,
  init: RequestInit | undefined,
  fallbackError: string,
): Promise<T> {
  const response = await fetch(url, {
    cache: 'no-store',
    ...init,
    signal: init?.signal ?? AbortSignal.timeout(DEFAULT_REQUEST_TIMEOUT_MS),
  });
  if (!response.ok) {
    throw await parseError(response, fallbackError);
  }
  const contentType = response.headers.get('Content-Type') || '';
  if (contentType.includes('application/json')) {
    return (await response.json()) as T;
  }
  return (await response.text()) as unknown as T;
}

export function fetchStatus(signal?: AbortSignal) {
  return request<StatusInfo>('/api/status', { signal, cache: 'no-store' }, 'Failed to load status');
}

/** Upper bound for a single diagnostics HTTP request (start/poll/cancel). */
export const LLM_TEST_HTTP_TIMEOUT_MS = 30_000;
/** Background job is polled, not streamed: 2 s keeps the UI responsive without
 *  hammering the device. */
export const LLM_TEST_POLL_INTERVAL_MS = 2_000;
/** A single failed poll must not end the observation of a background job. */
export const LLM_TEST_POLL_MAX_RETRIES = 3;
/** Provider warm-up, JSON parsing, TLS and queueing on top of the model time. */
export const LLM_TEST_DEADLINE_MARGIN_MS = 45_000;
export const LLM_TEST_MIN_DEADLINE_MS = 60_000;
export const LLM_TEST_MAX_DEADLINE_MS = 15 * 60_000;

export type LlmTestErrorKind = 'timeout' | 'network' | 'server' | 'deadline' | 'cancelled' | 'busy';

export class LlmTestError extends Error {
  readonly kind: LlmTestErrorKind;

  constructor(kind: LlmTestErrorKind, message?: string) {
    super(message ?? kind);
    this.name = 'LlmTestError';
    this.kind = kind;
  }
}

/** A tool round trip needs two sequential completions; everything else one. */
export function llmTestRequestCount(check: LlmTestKind): number {
  return check === 'tools' ? 2 : 1;
}

/**
 * Overall deadline for one diagnostic run. The device applies
 * `llm_timeout_ms` per LLM call, so a tool round trip may legitimately take
 * twice that long; the fixed margin covers warm-up and local processing.
 */
export function llmTestDeadlineMs(config: LlmTestConfig, check: LlmTestKind): number {
  const timeoutMs = Number(config.llm_timeout_ms);
  const perCall = Number.isFinite(timeoutMs) && timeoutMs > 0 ? timeoutMs : 120_000;
  const budget = perCall * llmTestRequestCount(check) + LLM_TEST_DEADLINE_MARGIN_MS;
  return Math.min(Math.max(budget, LLM_TEST_MIN_DEADLINE_MS), LLM_TEST_MAX_DEADLINE_MS);
}

/** Classify a fetch failure so the panel can localize the right message. */
export function llmTestErrorKind(err: unknown): LlmTestErrorKind {
  if (err instanceof LlmTestError) return err.kind;
  if (err instanceof HttpError) return err.status === 409 ? 'busy' : 'server';
  const name = (err as { name?: string } | null)?.name;
  if (name === 'TimeoutError' || name === 'AbortError') return 'timeout';
  if (err instanceof TypeError) return 'network';
  return 'server';
}

const isTimeoutError = (err: unknown): boolean => {
  const name = (err as { name?: string } | null)?.name;
  return name === 'TimeoutError' || name === 'AbortError';
};

export function startLlmTest(check: LlmTestKind, config: LlmTestConfig) {
  return request<{ job_id: number }>('/api/llm/test', {
    method: 'POST',
    signal: AbortSignal.timeout(LLM_TEST_HTTP_TIMEOUT_MS),
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ check, config }),
  }, 'Could not start LLM test');
}

export function fetchLlmTest(jobId: number) {
  return request<LlmTestResult>(`/api/llm/test?id=${jobId}`, {
    signal: AbortSignal.timeout(LLM_TEST_HTTP_TIMEOUT_MS),
  }, 'Could not read LLM test result');
}

/** Ask the device to cancel a running diagnostic job. */
export function cancelLlmTest(jobId: number) {
  return request<{ ok?: boolean; cancelled?: boolean }>(`/api/llm/test?id=${jobId}`, {
    method: 'DELETE',
    signal: AbortSignal.timeout(LLM_TEST_HTTP_TIMEOUT_MS),
  }, 'Could not cancel LLM test');
}

export type LlmTestWatchOptions = {
  /** Overall deadline computed by the caller (see llmTestDeadlineMs). */
  deadlineMs: number;
  signal?: AbortSignal;
  /** Invoked after every successful poll, including intermediate states. */
  onProgress?: (result: LlmTestResult, elapsedMs: number) => void;
  /** Invoked when a poll failed and another attempt will follow. */
  onRetry?: (attempt: number, err: unknown) => void;
};

const sleep = (ms: number, signal?: AbortSignal) =>
  new Promise<void>((resolve, reject) => {
    if (signal?.aborted) {
      reject(new LlmTestError('cancelled'));
      return;
    }
    const timer = window.setTimeout(() => {
      signal?.removeEventListener('abort', onAbort);
      resolve();
    }, ms);
    const onAbort = () => {
      window.clearTimeout(timer);
      reject(new LlmTestError('cancelled'));
    };
    signal?.addEventListener('abort', onAbort, { once: true });
  });

/**
 * Poll a background diagnostics job until it reaches a terminal state.
 *
 * Per-request timeouts and transient network failures are retried a bounded
 * number of times; the background job keeps running on the device, so a single
 * lost poll must not abort the observation. Only the overall deadline, an
 * explicit abort or the retry budget end the watch with an error.
 */
export async function watchLlmTest(jobId: number, options: LlmTestWatchOptions): Promise<LlmTestResult> {
  const startedAt = Date.now();
  let lastTransient: unknown = null;
  let consecutiveFailures = 0;

  for (;;) {
    if (options.signal?.aborted) throw new LlmTestError('cancelled');
    try {
      const next = await fetchLlmTest(jobId);
      consecutiveFailures = 0;
      lastTransient = null;
      options.onProgress?.(next, Date.now() - startedAt);
      if (isLlmTestTerminal(next)) return next;
    } catch (err) {
      if (isTimeoutError(err) || llmTestErrorKind(err) === 'network') {
        consecutiveFailures += 1;
        lastTransient = err;
        if (consecutiveFailures > LLM_TEST_POLL_MAX_RETRIES) {
          throw new LlmTestError(llmTestErrorKind(err), (err as Error).message);
        }
        options.onRetry?.(consecutiveFailures, err);
      } else {
        throw err;
      }
    }

    const elapsed = Date.now() - startedAt;
    if (elapsed >= options.deadlineMs) {
      throw new LlmTestError('deadline', lastTransient ? (lastTransient as Error).message : undefined);
    }
    await sleep(Math.min(LLM_TEST_POLL_INTERVAL_MS, options.deadlineMs - elapsed), options.signal);
  }
}

/** Fetch a subset of the configuration, filtered by group names. */
export function fetchConfigGroups(groups: ConfigGroup[] | 'all') {
  if (groups === 'all') {
    return request<Partial<AppConfig>>('/api/config', { signal: AbortSignal.timeout(10000) }, 'Failed to load config');
  }
  if (groups.length === 0) {
    return Promise.resolve({} as Partial<AppConfig>);
  }
  const qs = 'groups=' + encodeURIComponent(groups.join(','));
  return request<Partial<AppConfig>>('/api/config?' + qs, { signal: AbortSignal.timeout(10000) }, 'Failed to load config');
}

/** Fetch individual named fields (advanced). */
export function fetchConfigFields(fields: (keyof AppConfig)[]) {
  if (fields.length === 0) return Promise.resolve({} as Partial<AppConfig>);
  const qs = 'fields=' + encodeURIComponent(fields.join(','));
  return request<Partial<AppConfig>>('/api/config?' + qs, { signal: AbortSignal.timeout(10000) }, 'Failed to load config');
}

/** Compare the full authoritative config readback with the intended patch.
 * Secrets are never echoed, so a non-empty secret can only be verified as
 * configured; only an explicit clear can be matched exactly. */
function verifyConfigPatch(
  state: Partial<AppConfig>,
  patch: Partial<AppConfig>,
): ReadbackVerdict {
  let unverifiable = false;
  for (const key of Object.keys(patch) as (keyof AppConfig)[]) {
    const expected = patch[key] ?? '';
    const actual = state[key];
    if (actual === undefined) {
      unverifiable = true;
      continue;
    }
    if (SECRET_CONFIG_FIELDS.includes(key)) {
      if (expected === '') {
        if (actual !== '') return 'not-applied';
      } else if (actual === '') {
        return 'not-applied';
      } else {
        // A configured secret is always presented as a mask, so a matching
        // readback cannot distinguish this write from a previous credential.
        unverifiable = true;
      }
      continue;
    }
    if (actual !== expected) return 'not-applied';
  }
  return unverifiable ? 'unverifiable' : 'applied';
}

/** Partial save: only keys present in the patch are written; absent
 * keys remain untouched in NVS. A timeout or 5xx is reconciled with one
 * bounded config readback instead of being reported as a definite failure. */
export async function saveConfigPatch(patch: Partial<AppConfig>) {
  const result = await reconcileMutation<
    { ok?: boolean; applied?: number; message?: string; error?: string },
    Partial<AppConfig>
  >({
    write: () => request(
      '/api/config',
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(patch),
      },
      'Failed to save config',
    ),
    readback: (signal) => request<Partial<AppConfig>>(
      '/api/config',
      { signal },
      'Failed to read back saved config',
    ),
    verify: (state) => verifyConfigPatch(state, patch),
  });
  if (result.reconciled) {
    return { ok: true, applied: Object.keys(patch).length } satisfies {
      ok: boolean;
      applied: number;
    };
  }
  return result.response;
}

/* ── Telegram integration (/api/im/telegram) ─────────────────────────────────
 * Registration timestamps are device uptime milliseconds, not wall clock, so
 * the UI renders them as "time after boot" and never as a date. */

export type TelegramLanguage = 'auto' | 'ru' | 'en';

export type TelegramRegistrationState = 'ok' | 'pending' | 'failed' | 'disabled';

export type TelegramRegistrationScopes = {
  default?: boolean | null;
  ru?: boolean | null;
  en?: boolean | null;
  chat?: boolean | null;
};

export type TelegramRegistrationInfo = {
  state?: TelegramRegistrationState | string | null;
  ok?: boolean | null;
  attempts?: number | null;
  commands?: number | null;
  last_attempt_ms?: number | null;
  last_success_ms?: number | null;
  last_error?: string | null;
  scopes?: TelegramRegistrationScopes | null;
};

export type TelegramCommand = {
  id: string;
  category?: string | null;
  description_en?: string | null;
  description_ru?: string | null;
  args_en?: string | null;
  args_ru?: string | null;
  available?: boolean | null;
  in_menu?: boolean | null;
  needs_confirm?: boolean | null;
};

export type TelegramIntegration = {
  commands?: TelegramCommand[] | null;
  bot_username?: string | null;
  /** Firmware sends the string "true"/"false". */
  running?: string | boolean | null;
  language?: TelegramLanguage | string | null;
  live_progress?: boolean | null;
  auto_register_commands?: boolean | null;
  registration?: TelegramRegistrationInfo | null;
};

/** A refresh triggers real Bot API calls, so it needs more than a plain GET. */
export const TELEGRAM_REFRESH_TIMEOUT_MS = 20_000;

export function fetchTelegramIntegration(signal?: AbortSignal) {
  return request<TelegramIntegration>(
    '/api/im/telegram',
    { signal },
    'Failed to load the Telegram integration',
  );
}

export function refreshTelegramCommands() {
  return request<{ ok?: boolean }>(
    '/api/im/telegram/commands/refresh',
    { method: 'POST', signal: AbortSignal.timeout(TELEGRAM_REFRESH_TIMEOUT_MS) },
    'Failed to refresh Telegram commands',
  );
}

export async function fetchCapabilities() {
  const data = await request<{ items: CapabilityItem[] }>(
    '/api/capabilities',
    undefined,
    'Failed to load capabilities',
  );
  return Array.isArray(data.items) ? data.items : [];
}

export async function fetchLuaModules() {
  const data = await request<{ items: LuaModuleItem[] }>(
    '/api/lua-modules',
    undefined,
    'Failed to load Lua modules',
  );
  return Array.isArray(data.items) ? data.items : [];
}

export type FileListResponse = {
  path: string;
  entries: FileEntry[];
  offset?: number;
  limit?: number;
  total?: number;
  has_more?: boolean;
  hash_complete?: boolean;
  invalid_count?: number;
  inaccessible_count?: number;
  problem?: {
    invalid_count: number;
    inaccessible_count: number;
    detail: string;
  };
};

export type FileListOptions = {
  signal?: AbortSignal;
  offset?: number;
  limit?: number;
  /** Opt-in content hashes for folder-export verification (bounded server budget). */
  hash?: boolean;
};

export async function fetchFileList(path: string, options: FileListOptions = {}) {
  const params = new URLSearchParams({ path });
  if (options.offset !== undefined) params.set('offset', String(options.offset));
  if (options.limit !== undefined) params.set('limit', String(options.limit));
  if (options.hash) params.set('hash', '1');
  return request<FileListResponse>(
    '/api/files?' + params.toString(),
    { signal: options.signal },
    'Failed to load file list',
  );
}

/** Bounded page of damaged/unreadable entries; never requested with the main list. */
export async function fetchFileProblems(
  path: string,
  options: FileListOptions = {},
) {
  const params = new URLSearchParams({ path });
  if (options.offset !== undefined) params.set('offset', String(options.offset));
  if (options.limit !== undefined) params.set('limit', String(options.limit));
  return request<FileListResponse>(
    '/api/files/problems?' + params.toString(),
    { signal: options.signal },
    'Failed to load damaged filesystem entries',
  );
}

/** Build a /files URL without letting spaces, '#', '?' or Unicode change the
 * requested path identity. Slashes remain path separators. */
export function fileUrl(path: string): string {
  const encoded = path.split('/').map((segment) => encodeURIComponent(segment)).join('/');
  return '/files' + (encoded.startsWith('/') ? encoded : '/' + encoded);
}

export async function fetchFileContent(
  path: string,
  options: { allowMissing?: boolean; signal?: AbortSignal } = {},
) {
  const response = await fetch(fileUrl(path), { cache: 'no-store', signal: options.signal });
  if (!response.ok) {
    if (options.allowMissing && response.status === 404) {
      return { content: '', missing: true };
    }
    throw await parseError(response, 'Failed to load file');
  }
  return { content: await response.text(), missing: false };
}

export async function saveFileContent(path: string, content: string | Blob) {
  const body =
    content instanceof Blob ? content : new Blob([content], { type: 'text/plain; charset=utf-8' });
  const result = await reconcileMutation<
    unknown,
    { found: boolean; text?: string; bytes?: Uint8Array }
  >({
    write: () => request<unknown>(
      '/api/files/upload?path=' + encodeURIComponent(path),
      { method: 'POST', body },
      'Failed to save file',
    ),
    readback: async (signal) => {
      const response = await fetch(fileUrl(path), { cache: 'no-store', signal });
      if (response.status === 404) return { found: false };
      if (!response.ok) throw await parseError(response, 'Failed to verify saved file');
      if (typeof content === 'string') {
        return { found: true, text: await response.text() };
      }
      return { found: true, bytes: new Uint8Array(await response.arrayBuffer()) };
    },
    verify: async (state) => {
      if (!state.found) return 'not-applied';
      if (typeof content === 'string') {
        return state.text === content ? 'applied' : 'not-applied';
      }
      const expected = new Uint8Array(await content.arrayBuffer());
      const actual = state.bytes ?? new Uint8Array();
      if (expected.length !== actual.length) return 'not-applied';
      for (let i = 0; i < expected.length; i++) {
        if (expected[i] !== actual[i]) return 'not-applied';
      }
      return 'applied';
    },
  });
  return result.reconciled ? { ok: true } : result.response;
}

/** First page of the parent listing used to verify a file mutation. The
 *  server clamps this to its own bounded page size. */
const FILE_READBACK_PAGE_LIMIT = 200;

function canonicalStoragePath(path: string): string {
  const trimmed = path.replace(/\/+$/, '');
  return trimmed || '/';
}

function parentStoragePath(path: string): string {
  const normalized = canonicalStoragePath(path);
  const slash = normalized.lastIndexOf('/');
  return slash <= 0 ? '/' : normalized.slice(0, slash);
}

function storageEntryAt(page: FileListResponse, path: string): FileEntry | undefined {
  const target = canonicalStoragePath(path);
  return (page.entries ?? []).find(
    (entry) => canonicalStoragePath(entry.path) === target,
  );
}

/** The readback must describe the directory that was asked for; a mismatched
 *  page cannot prove either the presence or the absence of the target. */
function listingMatchesParent(page: FileListResponse, path: string): boolean {
  return canonicalStoragePath(page.path ?? '') === parentStoragePath(path);
}

/** A committed upload leaves a regular file at the exact path with the
 *  uploaded byte count. An incomplete listing cannot prove absence, and a
 *  different size proves the old file is still in place. */
function verifyUploadedFile(
  page: FileListResponse,
  path: string,
  size: number,
): ReadbackVerdict {
  if (!listingMatchesParent(page, path)) return 'unverifiable';
  const entry = storageEntryAt(page, path);
  if (!entry) return page.has_more ? 'unverifiable' : 'not-applied';
  if (entry.is_dir) return 'not-applied';
  return entry.size === size ? 'applied' : 'not-applied';
}

/** mkdir treats EEXIST as success, so an existing directory satisfies the
 *  mutation; any other occupant of the path does not. */
function verifyCreatedFolder(page: FileListResponse, path: string): ReadbackVerdict {
  if (!listingMatchesParent(page, path)) return 'unverifiable';
  const entry = storageEntryAt(page, path);
  if (!entry) return page.has_more ? 'unverifiable' : 'not-applied';
  return entry.is_dir ? 'applied' : 'not-applied';
}

export async function uploadFile(path: string, file: File) {
  const result = await reconcileMutation<unknown, FileListResponse>({
    // The upload body is never re-sent; only the resulting file is inspected.
    write: () => request<unknown>(
      '/api/files/upload?path=' + encodeURIComponent(path),
      { method: 'POST', body: file },
      'Failed to upload file',
    ),
    readback: (signal) => fetchFileList(parentStoragePath(path), {
      signal,
      limit: FILE_READBACK_PAGE_LIMIT,
    }),
    verify: (page) => verifyUploadedFile(page, path, file.size),
  });
  return result.reconciled ? { ok: true } : result.response;
}

export async function createFolder(path: string, options: { recursive?: boolean } = {}) {
  const body: { path: string; recursive?: boolean } = { path };
  if (options.recursive) {
    body.recursive = true;
  }
  const result = await reconcileMutation<unknown, FileListResponse>({
    write: () => request<unknown>(
      '/api/files/mkdir',
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(body),
      },
      'Failed to create folder',
    ),
    readback: (signal) => fetchFileList(parentStoragePath(path), {
      signal,
      limit: FILE_READBACK_PAGE_LIMIT,
    }),
    verify: (page) => verifyCreatedFolder(page, path),
  });
  return result.reconciled ? { ok: true } : result.response;
}

export async function deletePath(path: string, options: { recursive?: boolean } = {}) {
  let url = '/api/files?path=' + encodeURIComponent(path);
  if (options.recursive) {
    url += '&recursive=1';
  }
  const result = await reconcileMutation<unknown, FileListResponse>({
    write: () => request<unknown>(url, { method: 'DELETE' }, 'Failed to delete path'),
    readback: (signal) => fetchFileList(parentStoragePath(path), { signal }),
    verify: (page) => {
      const target = canonicalStoragePath(path);
      const entries = page.entries ?? [];
      if (entries.some((entry) => canonicalStoragePath(entry.path) === target)) {
        return 'not-applied';
      }
      // A later page may still contain the target; only the first bounded
      // page is authoritative when the parent fits in one listing.
      return page.has_more ? 'unverifiable' : 'applied';
    },
  });
  return result.reconciled ? { ok: true } : result.response;
}

/** Build a folder TAR only after the whole tree has been listed and every
 * file matched its listed size. The exporter re-lists the tree after the
 * downloads and rejects the export (code `changed`) instead of returning a
 * mixed blob when paths, types, sizes or available identity fields changed.
 * Without server identity, a same-size same-path content replacement cannot be
 * observed; see folderArchive.ts for the exact guarantee boundary. */
export async function downloadFolderTar(
  path: string,
  onProgress?: (done: number, total: number) => void,
  signal?: AbortSignal,
): Promise<Blob> {
  return downloadFolderArchive(
    path,
    { list: (path, options) => fetchFileList(path, { ...options, hash: true }), fileUrl },
    { onProgress, signal },
  );
}

export async function restartDevice() {
  return request<{ ok?: boolean; message?: string }>(
    '/api/restart',
    { method: 'POST' },
    'Failed to restart device',
  );
}

export type WebImLink = { url: string; label: string };
export type WebImMessage = {
  seq: number;
  role: string;
  text: string;
  ts_ms?: number;
  links?: WebImLink[];
};

export type WebImStatusResponse = {
  ok?: boolean;
  bound?: boolean;
};

export async function fetchWebimStatus() {
  return request<WebImStatusResponse>(
    '/api/webim/status',
    undefined,
    'Failed to read Web IM status',
  );
}

/** Browser WebSocket URL for live assistant events (`CONFIG_HTTPD_WS_SUPPORT` must be enabled). */
export function webimWebSocketUrl(): string {
  if (typeof window === 'undefined') {
    return 'ws://127.0.0.1/ws/webim';
  }
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
  return `${proto}//${window.location.host}/ws/webim`;
}

export type WebImSession = {
  session: string;
  title: string;
  source: string;
  chat_id: string;
  alias: string;
  activity_order: number;
  /** Device timestamp of the last message, when the catalog provides it. */
  updated_at?: number;
  last_message_at?: number;
  pinned?: boolean;
  title_manual?: boolean;
  delivery_state?: string;
  agent_id?: number;
  reply_channel: string;
  can_send: boolean;
  run_state: 'idle' | 'queued' | 'running';
};

export type WebImPhase =
  | 'idle'
  | 'preparing_context'
  | 'waiting_llm'
  | 'executing_tool'
  | 'processing_result'
  | 'generating_response';

export type WebImProgress = {
  active: boolean;
  phase: WebImPhase;
  tool: string | null;
  model: string;
  iterations: number;
  tool_calls: number;
  queue_depth: number;
};
export type WebImSessionPage = { items: WebImSession[]; has_more: boolean; next_cursor: number; boot_id: string };
export type WebImHistory = { delivery_state?: string; messages: WebImMessage[]; total: number; revision: number; has_more: boolean; next_before: number; run_state: WebImSession['run_state']; boot_id: string };

export function fetchWebimSessions(
  source = 'all',
  cursor = 0,
  options: { signal?: AbortSignal } = {},
) {
  return request<WebImSessionPage>(`/api/webim/sessions?source=${encodeURIComponent(source)}&cursor=${cursor}`, { signal: options.signal ?? AbortSignal.timeout(10000) }, 'Could not load conversations');
}
export function fetchWebimSession(id: string, options: { signal?: AbortSignal } = {}) {
  return request<WebImSession>(
    `/api/webim/sessions/${encodeURIComponent(id)}`,
    { signal: options.signal ?? AbortSignal.timeout(10000) },
    'Conversation unavailable',
  );
}
export function fetchWebimProgress(session: string) {
  return request<WebImProgress>(
    `/api/webim/progress?session=${encodeURIComponent(session)}`,
    { signal: AbortSignal.timeout(4000) },
    'Could not read request progress',
  );
}
export async function cancelWebimRequest(session: string) {
  const result = await reconcileMutation<
    { ok: boolean; error?: string },
    { found: boolean; run_state?: WebImSession['run_state'] }
  >({
    write: () => request<{ ok: boolean; error?: string }>(
      '/api/webim/cancel',
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ session }),
        signal: AbortSignal.timeout(8000),
      },
      'Could not stop the request',
    ),
    readback: async (signal) => {
      try {
        const state = await fetchWebimSession(session, { signal });
        return { found: true, run_state: state.run_state };
      } catch (error) {
        if (error instanceof HttpError && error.status === 404) return { found: false };
        throw error;
      }
    },
    verify: (state) => {
      // A missing session cannot have accepted the cancel. A non-idle run may
      // be in the middle of honouring it, so only idle proves it completed.
      if (!state.found) return 'not-applied';
      return state.run_state === 'idle' ? 'applied' : 'unverifiable';
    },
  });
  return result.reconciled ? { ok: true } : result.response;
}
export function fetchWebimHistory(
  id: string,
  before = 0,
  options: { signal?: AbortSignal } = {},
) {
  return request<WebImHistory>(`/api/webim/sessions/${encodeURIComponent(id)}/messages?before=${before}`, { signal: options.signal ?? AbortSignal.timeout(10000) }, 'Could not load history');
}
export async function createWebimSession() {
  // A freshly created session has no title and no messages, which the catalog
  // omits, so a lost response leaves no identifier to search for. Read once to
  // bound the wait, then report the explicit unknown instead of creating a
  // duplicate session.
  return reconcileUnidentifiableCreate<WebImSession>({
    write: () => request<WebImSession>(
      '/api/webim/sessions',
      { method: 'POST' },
      'Could not create conversation',
    ),
    readback: async (signal) => {
      await fetchWebimSessions('all', 0, { signal });
    },
  });
}
export async function renameWebimSession(id: string, title: string) {
  const result = await reconcileMutation<WebImSession, WebImSession>({
    write: () => request<WebImSession>(
      `/api/webim/sessions/${encodeURIComponent(id)}`,
      { method: 'PATCH', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ title }) },
      'Could not rename conversation',
    ),
    readback: (signal) => fetchWebimSession(id, { signal }),
    verify: (session) => session.title === title ? 'applied' : 'not-applied',
  });
  return result.reconciled ? result.state : result.response;
}
export async function setWebimSessionPinned(id: string, pinned: boolean) {
  const result = await reconcileMutation<WebImSession, WebImSession>({
    write: () => request<WebImSession>(
      `/api/webim/sessions/${encodeURIComponent(id)}`,
      { method: 'PATCH', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ pinned }) },
      'Could not update conversation',
    ),
    readback: (signal) => fetchWebimSession(id, { signal }),
    verify: (session) => typeof session.pinned === 'boolean'
      ? (session.pinned === pinned ? 'applied' : 'not-applied')
      : 'unverifiable',
  });
  return result.reconciled ? result.state : result.response;
}
export async function deleteWebimSession(id: string) {
  const result = await reconcileMutation<{ ok: boolean }, { found: boolean }>({
    write: () => request<{ ok: boolean }>(
      `/api/webim/sessions/${encodeURIComponent(id)}`,
      { method: 'DELETE' },
      'Could not delete conversation',
    ),
    readback: async (signal) => {
      try {
        await fetchWebimSession(id, { signal });
        return { found: true };
      } catch (error) {
        if (error instanceof HttpError && error.status === 404) return { found: false };
        throw error;
      }
    },
    verify: (state) => state.found ? 'not-applied' : 'applied',
  });
  return result.reconciled ? { ok: true } : result.response;
}
export type SendWebimMessageOptions = {
  /** Highest history seq the caller had already observed before sending.
   *  A matching record at or below it cannot belong to this send. */
  afterSeq?: number;
};

export async function sendWebimMessage(
  session: string,
  messageId: string,
  text: string,
  files: string[] = [],
  options: SendWebimMessageOptions = {},
) {
  const afterSeq = options.afterSeq;
  // The device stores the file references after the text, separated by
  // newlines; the history readback must compare the same canonical string.
  const expectedText = text + files.map((path) => `\n/files${path}`).join('');
  const result = await reconcileMutation<
    { run_id: number; boot_id: string },
    { boot_id: string; messages: WebImMessage[]; run_state: WebImSession['run_state'] }
  >({
    write: () => request<{ run_id: number; boot_id: string }>('/api/webim/send', {
      method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ session, client_message_id: messageId, text, files }),
      signal: AbortSignal.timeout(15000),
    }, 'Could not send message'),
    readback: async (signal) => {
      const history = await fetchWebimHistory(session, 0, { signal });
      return {
        boot_id: typeof history.boot_id === 'string' ? history.boot_id : '',
        messages: Array.isArray(history.messages) ? history.messages : [],
        run_state: history.run_state,
      };
    },
    verify: (state) => {
      if (state.messages.some(
        (message) => message.role === 'user' &&
          message.text === expectedText &&
          (afterSeq === undefined || message.seq > afterSeq),
      )) {
        return 'applied';
      }
      // The user record is persisted when its run starts; a queued or running
      // session may already hold this message even though it is not visible.
      return state.run_state === 'idle' ? 'not-applied' : 'unverifiable';
    },
  });
  // The accepted receipt id is not recoverable from history; no caller uses
  // it, but the boot id keeps the restart detector accurate.
  return result.reconciled
    ? { run_id: 0, boot_id: result.state.boot_id }
    : result.response;
}

/* ── /api/skills ─────────────────────────────────────────────────────────── */

export type SkillCatalogItem = {
  id: string;
  summary: string;
  file: string;
  mode: 'system' | 'runtime';
  runtime: boolean;
  source: 'system' | 'data';
  cap_groups: string[];
};

export async function fetchSkills() {
  const data = await request<{ skills: SkillCatalogItem[]; count: number }>(
    '/api/skills',
    { signal: AbortSignal.timeout(8000) },
    'Could not load the skills catalog',
  );
  return Array.isArray(data.skills) ? data.skills : [];
}

/** Read-only expanded SKILL.md body for the catalog detail dialog. */
export async function fetchSkillContent(id: string) {
  const data = await request<{ id: string; content: string }>(
    `/api/skills/content?id=${encodeURIComponent(id)}`,
    { signal: AbortSignal.timeout(10000) },
    'Could not load the skill document',
  );
  return typeof data.content === 'string' ? data.content : '';
}

/* ── /api/automations ─────────────────────────────────────────────────────── */

export type AutomationType = 'reminder' | 'agent_task' | 'monitoring' | 'capability_task';
export type AutomationScheduleKind = 'once' | 'daily' | 'weekly' | 'interval' | 'cron';
export type AutomationDeliveryChannel = 'telegram' | 'web' | 'none';
export type AutomationNotifyPolicy = 'always' | 'on_change' | 'on_error' | 'never';
export type AutomationMisfirePolicy = 'skip' | 'run_once';
export type AutomationCompareOp = 'gt' | 'lt' | 'ge' | 'le' | 'eq' | 'ne';
/** Result of one run. Delivery is reported separately in `delivery`. */
export type AutomationExecutionState =
  | 'queued'
  | 'running'
  | 'success'
  | 'no_changes'
  | 'failed'
  | 'timeout'
  | 'cancelled'
  | 'skipped'
  | 'interrupted'
  /** Legacy history records written before delivery was split from state.
   *  Never produced by current firmware; rendered as a warning. */
  | 'delivery_failed';

/** Delivery machine state of a finished run. */
export type AutomationDeliveryState =
  | 'pending'
  | 'sending'
  | 'delivered'
  | 'failed'
  | 'not_sent'
  | 'unknown'
  | 'stored'
  | 'skipped'
  | 'unavailable';

export type AutomationSchedule = {
  kind: AutomationScheduleKind;
  at_ms: number;
  time: string;
  /** 0 = Sunday … 6 = Saturday. */
  weekdays: number[];
  interval_ms: number;
  cron: string;
  start_at_ms: number;
  end_at_ms: number;
  max_runs: number;
};

export type AutomationDelivery = {
  channel: AutomationDeliveryChannel;
  chat_id: string;
  policy: AutomationNotifyPolicy;
};

export type AutomationLimits = {
  timeout_ms: number;
  token_budget: number;
  max_output_tokens: number;
  max_tool_calls: number;
  max_iterations: number;
  retries: number;
};

export type AutomationCompare = {
  op: AutomationCompareOp | '';
  threshold: number;
  path: string;
};

export type AutomationDefinition = {
  id: string;
  name: string;
  description: string;
  type: AutomationType;
  enabled: boolean;
  paused: boolean;
  revision: number;
  schedule: AutomationSchedule;
  capability: string;
  input: Record<string, unknown>;
  delivery: AutomationDelivery;
  limits: AutomationLimits;
  misfire: AutomationMisfirePolicy;
  compare: AutomationCompare;
  tools: string[];
};

/** Compact snapshot of the last run, persisted beside the automation state.
 *  Produced by the Automation Manager, not by the scheduler. */
export type AutomationLastExecution = {
  id: string;
  state: AutomationExecutionState;
  delivery: AutomationDeliveryState | '' | (string & {});
  /** Explicit provenance: false proves that no send started. */
  delivery_attempted?: boolean;
  /** Confirmed user retries already spent (0 or 1). */
  delivery_retries?: number;
  /** True only when the device would accept one explicit delivery retry. */
  delivery_retryable?: boolean;
  started_ms: number;
  finished_ms: number;
  duration_ms: number;
  iterations: number;
  tool_calls: number;
  prompt_tokens: number;
  completion_tokens: number;
  changed: boolean;
  usage_estimated: boolean;
  summary: string;
  error: string;
};

/** Runtime counters added by the list endpoint. */
export type AutomationRuntime = {
  /** The list endpoint omits some counters when the scheduler has no snapshot
   *  for the task, so callers must treat them as possibly absent. */
  next_ms?: number;
  last_fire_ms?: number;
  run_count?: number;
  missed_count?: number;
  /** cap_scheduler_status_t: -1 unknown, 0 scheduled, 1 paused, 2 running,
   *  3 completed, 4 error, 5 disabled. */
  scheduler_status: number;
  /** Last completed attempt; absent until the first run. */
  last_execution?: AutomationLastExecution | null;
};

export type AutomationItem = AutomationDefinition & AutomationRuntime;
export type AutomationDetail = AutomationDefinition & { instruction?: string };

/** Live worker state, independent of the scheduler snapshot. */
export type AutomationWorkerActive = {
  automation_id: string;
  exec_id: string;
};

export type AutomationWorkerQueueEntry = {
  automation_id: string;
  exec_id: string;
  manual: boolean;
  scheduled_ms: number;
};

export type AutomationWorkerRuntime = {
  active: AutomationWorkerActive | null;
  queue: AutomationWorkerQueueEntry[];
  queue_depth: number;
  slot_blocked: boolean;
};

/** A natural-language automation proposal created from Web Chat or IM.
 *  Drafts expire after 15 minutes and must be confirmed or cancelled. */
export type AutomationDraft = {
  id: string;
  def: AutomationDefinition;
  instruction: string;
  /** Web session id, Telegram chat id, or legacy "web". */
  owner: string;
  created_ms: number;
  expires_ms: number;
};

export type AutomationListResponse = {
  items: AutomationItem[];
  offset: number;
  limit: number;
  runtime?: AutomationWorkerRuntime | null;
};

export type AutomationHistoryResponse = {
  items: AutomationExecution[];
  offset: number;
  limit: number;
};

export type AutomationExecution = {
  id: string;
  automation_id: string;
  automation_name: string;
  event_id: string;
  request_id: number;
  state: AutomationExecutionState;
  scheduled_ms: number;
  started_ms: number;
  finished_ms: number;
  duration_ms: number;
  iterations: number;
  tool_calls: number;
  prompt_tokens: number;
  completion_tokens: number;
  changed: boolean;
  /** True only when the result was actually delivered to the target channel. */
  notified: boolean;
  /** Delivery state; empty on history records written by older firmware. */
  delivery: AutomationDeliveryState | '' | (string & {});
  /** False proves no send started; absent on legacy records. */
  delivery_attempted?: boolean;
  /** Confirmed user retries already spent (0 or 1). */
  delivery_retries?: number;
  /** True only when the device would accept one explicit delivery retry. */
  delivery_retryable?: boolean;
  summary: string;
  error: string;
  hash: string;
  result?: string;
};

export type AutomationSummary = {
  total: number;
  /** Raw `enabled` flags, including paused definitions. */
  enabled: number;
  /** Enabled, not paused and not a finished one-shot task. */
  active?: number;
  disabled?: number;
  paused: number;
  /** Finished one-shot definitions. */
  completed?: number;
  /** Active definitions with a future fire time. */
  scheduled?: number;
  running: number;
  queued?: number;
  failed: number;
  timed_out?: number;
  interrupted?: number;
  next_ms: number;
  history_bytes: number;
  defs_bytes: number;
  history_limit_bytes: number;
  queue_depth: number;
  now_ms: number;
  /** DATA filesystem capacity, when the firmware reports it. */
  storage_total_bytes?: number | null;
  storage_free_bytes?: number | null;
  /** Device-computed low-storage flag (history pruning may run). */
  storage_warning?: boolean | null;
  /** Real scheduler slot usage reported by the scheduler. */
  scheduler_used?: number | null;
  scheduler_max?: number | null;
  scheduler_managed?: number | null;
  scheduler_legacy?: number | null;
  scheduler_free?: number | null;
  scheduler_full?: boolean | null;
  /** Legacy diagnostics fields kept for older firmware. */
  scheduler_max_items?: number | null;
  scheduler_total?: number | null;
  runtime?: AutomationWorkerRuntime | null;
};

export type AutomationSettings = {
  time_valid: boolean;
  now_ms: number;
  timezone: string;
  scheduler_total: number;
  scheduler_enabled: number;
  queue_depth: number;
  max_items: number;
  history_per_task: number;
  history_limit_bytes: number;
  next_ms: number;
  history_bytes: number;
  defs_bytes: number;
  /** Present on newer firmware; the summary is used as a fallback. */
  storage_total_bytes?: number | null;
  storage_free_bytes?: number | null;
  storage_warning?: boolean | null;
  scheduler_max_items?: number | null;
};

export type LegacySchedulerEntry = {
  id: string;
  event_type: string;
  text: string;
  kind: string;
  cron_expr: string;
  interval_ms: number;
  start_at_ms: number;
  enabled: boolean;
  status: string;
  next_fire_ms: number;
  last_fire_ms: number;
  run_count: number;
  legacy: true;
  missed_count?: number;
  last_error_code?: number;
  event_key?: string;
  source_channel?: string;
  chat_id?: string;
};

export type AutomationAction = 'enable' | 'disable' | 'pause' | 'resume' | 'run' | 'cancel';

type AutomationOk = { ok: boolean; error?: string };

function automationFailure(response: AutomationOk, fallback: string): Error {
  return new Error(response.error || fallback);
}

export function fetchAutomations(
  options: { offset?: number; limit?: number; query?: string; signal?: AbortSignal } = {},
) {
  const offset = options.offset ?? 0;
  const limit = options.limit ?? 100;
  const query = options.query?.trim() ?? '';
  const params = new URLSearchParams({ offset: String(offset), limit: String(limit) });
  if (query) params.set('query', query);
  return request<AutomationListResponse>(
    `/api/automations?${params.toString()}`,
    { signal: options.signal },
    'Could not load automations',
  );
}

export function fetchAutomation(id: string, options: { signal?: AbortSignal } = {}) {
  return request<AutomationDetail>(
    `/api/automations?id=${encodeURIComponent(id)}`,
    { signal: options.signal },
    'Could not load automation',
  );
}

/** Bounded page of definitions used to recover a create whose response was
 *  lost. The server caps a page at 100 items. */
const AUTOMATION_READBACK_LIMIT = 100;

const AUTOMATION_IDENTITY_FIELDS = [
  'name',
  'description',
  'type',
  'enabled',
  'paused',
  'capability',
] as const satisfies readonly (keyof AutomationDefinition)[];

function sameWeekdays(a: readonly number[] | undefined, b: readonly number[] | undefined): boolean {
  return JSON.stringify(a ?? []) === JSON.stringify(b ?? []);
}

/** Compare the stable definition fields that the editor always sends. The
 *  device normalizes nothing else, so a matching readback identifies the
 *  intended definition; inputs and limits are order-sensitive JSON and are
 *  deliberately not compared. */
function automationDefinitionMatches(
  actual: Partial<AutomationDefinition>,
  expected: Partial<AutomationDefinition>,
): boolean {
  for (const field of AUTOMATION_IDENTITY_FIELDS) {
    if (expected[field] !== undefined && !Object.is(actual[field], expected[field])) {
      return false;
    }
  }
  const schedule = expected.schedule;
  if (schedule) {
    if (!actual.schedule) return false;
    if (schedule.kind !== undefined && actual.schedule.kind !== schedule.kind) return false;
    if (schedule.time !== undefined && actual.schedule.time !== schedule.time) return false;
    if (schedule.cron !== undefined && actual.schedule.cron !== schedule.cron) return false;
    if (schedule.interval_ms !== undefined && actual.schedule.interval_ms !== schedule.interval_ms) return false;
    if (schedule.weekdays !== undefined && !sameWeekdays(actual.schedule.weekdays, schedule.weekdays)) {
      return false;
    }
  }
  const delivery = expected.delivery;
  if (delivery) {
    if (!actual.delivery) return false;
    if (delivery.channel !== undefined && actual.delivery.channel !== delivery.channel) return false;
    if (delivery.policy !== undefined && actual.delivery.policy !== delivery.policy) return false;
    if (delivery.chat_id !== undefined && actual.delivery.chat_id !== delivery.chat_id) return false;
  }
  return true;
}

type CreatedAutomationReadback =
  | { kind: 'by-id'; found: boolean; detail?: AutomationDetail }
  | { kind: 'list'; items: AutomationItem[]; limit: number };

/** A create response carries the generated id; once it is lost, the only
 *  evidence is an authoritative definition with the same identity. When the
 *  caller supplied an id, read that exact definition instead. */
async function readCreatedAutomationState(
  expected: Partial<AutomationDefinition>,
  signal: AbortSignal,
): Promise<CreatedAutomationReadback> {
  if (expected.id) {
    try {
      return { kind: 'by-id', found: true, detail: await fetchAutomation(expected.id, { signal }) };
    } catch (error) {
      if (error instanceof HttpError && error.status === 404) return { kind: 'by-id', found: false };
      throw error;
    }
  }
  const name = expected.name?.trim();
  if (!name) throw new Error('The created automation has no id or name to verify');
  const page = await fetchAutomations({
    offset: 0,
    limit: AUTOMATION_READBACK_LIMIT,
    query: name,
    signal,
  });
  return {
    kind: 'list',
    items: page.items ?? [],
    limit: page.limit || AUTOMATION_READBACK_LIMIT,
  };
}

function verifyCreatedAutomation(
  state: CreatedAutomationReadback,
  expected: Partial<AutomationDefinition>,
): ReadbackVerdict {
  if (state.kind === 'by-id') {
    if (!state.found || !state.detail) return 'not-applied';
    return automationDefinitionMatches(state.detail, expected) ? 'applied' : 'not-applied';
  }
  if (state.items.some((item) => automationDefinitionMatches(item, expected))) {
    return 'applied';
  }
  // A full page may hide the new definition beyond its bound; absence is not
  // proof in that case.
  return state.items.length >= state.limit ? 'unverifiable' : 'not-applied';
}

function createdAutomationId(
  state: CreatedAutomationReadback,
  expected: Partial<AutomationDefinition>,
): string | undefined {
  if (state.kind === 'by-id') {
    return state.found ? state.detail?.id ?? expected.id : undefined;
  }
  return state.items.find((item) => automationDefinitionMatches(item, expected))?.id;
}

export async function createAutomation(definition: Partial<AutomationDefinition>, instruction: string) {
  const result = await reconcileMutation<
    AutomationOk & { id?: string },
    CreatedAutomationReadback
  >({
    write: () => request<AutomationOk & { id?: string }>(
      '/api/automations',
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ definition, instruction }),
      },
      'Could not create automation',
    ),
    readback: (signal) => readCreatedAutomationState(definition, signal),
    verify: (state) => verifyCreatedAutomation(state, definition),
  });
  const response = result.reconciled
    ? { ok: true, id: createdAutomationId(result.state, definition) }
    : result.response;
  if (!response.ok) throw automationFailure(response, 'Could not create automation');
  return response;
}

type UpdatedAutomationReadback = { found: boolean; detail?: AutomationDetail };

async function readUpdatedAutomationState(
  id: string,
  signal: AbortSignal,
): Promise<UpdatedAutomationReadback> {
  try {
    return { found: true, detail: await fetchAutomation(id, { signal }) };
  } catch (error) {
    if (error instanceof HttpError && error.status === 404) return { found: false };
    throw error;
  }
}

/** A successful optimistic update advances the stored revision exactly once.
 *  If the revision did not advance the write did not commit; if it advanced but
 *  the definition differs, a later write may have superseded it. */
function verifyUpdatedAutomation(
  state: UpdatedAutomationReadback,
  expected: Partial<AutomationDefinition>,
  revision: number,
): ReadbackVerdict {
  if (!state.found || !state.detail) return 'not-applied';
  const stored = typeof state.detail.revision === 'number' ? state.detail.revision : 0;
  if (stored <= revision) return 'not-applied';
  return automationDefinitionMatches(state.detail, expected) ? 'applied' : 'unverifiable';
}

export async function updateAutomation(
  id: string,
  definition: Partial<AutomationDefinition>,
  instruction: string,
  revision: number,
) {
  const result = await reconcileMutation<AutomationOk, UpdatedAutomationReadback>({
    write: () => request<AutomationOk>(
      '/api/automations',
      {
        method: 'PUT',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ id, definition, instruction, revision }),
      },
      'Could not save automation',
    ),
    readback: (signal) => readUpdatedAutomationState(id, signal),
    verify: (state) => verifyUpdatedAutomation(state, definition, revision),
  });
  const response = result.reconciled ? { ok: true, id } : result.response;
  if (!response.ok) throw automationFailure(response, 'Could not save automation');
  return response;
}

export async function deleteAutomation(id: string) {
  const result = await reconcileMutation<AutomationOk, { found: boolean }>({
    write: () => request<AutomationOk>(
      `/api/automations?id=${encodeURIComponent(id)}`,
      { method: 'DELETE' },
      'Could not delete automation',
    ),
    readback: async (signal) => {
      try {
        await fetchAutomation(id, { signal });
        return { found: true };
      } catch (error) {
        if (error instanceof HttpError && error.status === 404) return { found: false };
        throw error;
      }
    },
    verify: (state) => state.found ? 'not-applied' : 'applied',
  });
  const response = result.reconciled ? { ok: true } : result.response;
  if (!response.ok) throw automationFailure(response, 'Could not delete automation');
  return response;
}

type AutomationActionReadback =
  | { kind: 'definition'; detail: AutomationDetail }
  | { kind: 'run'; active: boolean; queued: boolean }
  | { kind: 'cancel'; found: boolean; state?: AutomationExecutionState };

async function readAutomationActionState(
  action: AutomationAction,
  target: { id?: string; execution_id?: string },
  signal: AbortSignal,
): Promise<AutomationActionReadback> {
  if (action === 'run') {
    const page = await request<AutomationListResponse>(
      '/api/automations?offset=0&limit=100',
      { signal },
      'Could not read back automations',
    );
    return {
      kind: 'run',
      active: page.runtime?.active?.automation_id === target.id,
      queued: (page.runtime?.queue ?? []).some(
        (entry) => entry.automation_id === target.id,
      ),
    };
  }
  if (action === 'cancel') {
    if (!target.execution_id) throw new Error('Missing execution id');
    try {
      const execution = await request<AutomationExecution>(
        `/api/automations/execution?id=${encodeURIComponent(target.execution_id)}`,
        { signal },
        'Could not read back the execution',
      );
      return { kind: 'cancel', found: true, state: execution.state };
    } catch (error) {
      if (error instanceof HttpError && error.status === 404) {
        return { kind: 'cancel', found: false };
      }
      throw error;
    }
  }
  if (!target.id) throw new Error('Missing automation id');
  return {
    kind: 'definition',
    detail: await fetchAutomation(target.id, { signal }),
  };
}

function verifyAutomationAction(
  action: AutomationAction,
  state: AutomationActionReadback,
): ReadbackVerdict {
  if (state.kind === 'run') {
    // A completed run may leave the live worker queue before the readback;
    // without the lost execution id that state cannot be distinguished from
    // no run at all.
    return state.active || state.queued ? 'applied' : 'unverifiable';
  }
  if (state.kind === 'cancel') {
    if (!state.found) return 'unverifiable';
    if (state.state === 'cancelled') return 'applied';
    if (state.state === 'queued' || state.state === 'running') return 'unverifiable';
    return 'not-applied';
  }
  switch (action) {
    case 'enable':
      return state.detail.enabled === true ? 'applied' : 'not-applied';
    case 'disable':
      return state.detail.enabled === false ? 'applied' : 'not-applied';
    case 'pause':
      return state.detail.paused === true ? 'applied' : 'not-applied';
    case 'resume':
      return state.detail.paused === false ? 'applied' : 'not-applied';
    default:
      return 'unverifiable';
  }
}

export async function runAutomationAction(
  action: AutomationAction,
  target: { id?: string; execution_id?: string } = {},
) {
  const body: { action: AutomationAction; id?: string; execution_id?: string } = { action };
  if (target.id) body.id = target.id;
  if (target.execution_id) body.execution_id = target.execution_id;
  const result = await reconcileMutation<
    AutomationOk & { execution_id?: string },
    AutomationActionReadback
  >({
    write: () => request<AutomationOk & { execution_id?: string }>(
      '/api/automations/action',
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(body),
      },
      'Could not run the automation action',
    ),
    readback: (signal) => readAutomationActionState(action, target, signal),
    verify: (state) => verifyAutomationAction(action, state),
  });
  const response = result.reconciled ? { ok: true } : result.response;
  if (!response.ok) throw automationFailure(response, 'Could not run the automation action');
  return response;
}

export function fetchAutomationHistory(id?: string, offset = 0, limit = 20) {
  const params = new URLSearchParams({ offset: String(offset), limit: String(limit) });
  if (id) params.set('id', id);
  return request<AutomationHistoryResponse>(
    `/api/automations/history?${params.toString()}`,
    undefined,
    'Could not load execution history',
  );
}

export function fetchAutomationExecution(id: string) {
  return request<AutomationExecution>(
    `/api/automations/execution?id=${encodeURIComponent(id)}`,
    undefined,
    'Could not load execution',
  );
}

/** Explicit, confirmed retry of the latest terminal execution's notification. */
export type AutomationDeliveryRetryOutcome = 'accepted' | 'refused' | 'expired' | 'unknown';

export type AutomationDeliveryRetryResult = {
  /** Accepted by the transport and durably recorded as delivered. */
  ok: boolean;
  outcome: AutomationDeliveryRetryOutcome;
  /** Fine-grained device reason, e.g. "attempt_limit" or "superseded". */
  reason: string;
  delivery: AutomationDeliveryState | '' | (string & {});
  execution_id: string;
  retries_used: number;
  retries_remaining: number;
  /** The terminal outcome reached durable storage. */
  journal_updated: boolean;
  error?: string;
};

/** Reuse the stored result text/channel; the Agent is not run again. At most
 *  one confirmed retry per terminal execution is accepted by the device. */
export function retryAutomationDelivery(
  id: string,
  executionId: string,
  signal?: AbortSignal,
) {
  return request<AutomationDeliveryRetryResult>(
    '/api/automations/delivery-retry',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ id, execution_id: executionId, confirm: true }),
      signal: signal ?? AbortSignal.timeout(60_000),
    },
    'Could not request a delivery retry',
  );
}

export function previewAutomationSchedule(definition: Partial<AutomationDefinition>, count = 5) {
  return request<{ next: number[] }>(
    '/api/automations/preview',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ definition, count }),
    },
    'Could not preview the schedule',
  );
}

export function fetchAutomationSummary() {
  return request<AutomationSummary>(
    '/api/automations/summary',
    undefined,
    'Could not load automation summary',
  );
}

export function fetchAutomationSettings() {
  return request<AutomationSettings>(
    '/api/automations/settings',
    undefined,
    'Could not load scheduler settings',
  );
}

export function fetchAutomationLegacy() {
  return request<{ items: LegacySchedulerEntry[] }>(
    '/api/automations/legacy',
    undefined,
    'Could not load legacy scheduler entries',
  );
}

/** Drafts proposed by the agent from a natural-language request. */
export async function fetchAutomationDrafts(session?: string, signal?: AbortSignal) {
  const query = session ? `?session=${encodeURIComponent(session)}` : '';
  const data = await request<{ items: AutomationDraft[] }>(
    `/api/automations/drafts${query}`,
    { signal: signal ?? AbortSignal.timeout(8000) },
    'Could not load automation drafts',
  );
  return Array.isArray(data.items) ? data.items : [];
}

export type AutomationDraftAction = 'confirm' | 'cancel';

type DraftActionReadback =
  | { kind: 'draft'; present: boolean }
  | CreatedAutomationReadback;

async function readDraftState(
  id: string,
  session: string | undefined,
  signal: AbortSignal,
): Promise<{ kind: 'draft'; present: boolean }> {
  const drafts = await fetchAutomationDrafts(session, signal);
  return { kind: 'draft', present: drafts.some((draft) => draft.id === id) };
}

/** Confirm (create the automation) or cancel a pending draft.
 *
 *  A lost confirm response is verified against the created definition when the
 *  caller passes the draft's definition; a lost cancel is verified by the
 *  draft disappearing from the owner's inbox. A confirm without any expected
 *  definition cannot be identified and therefore stays unknown. */
export async function runAutomationDraftAction(
  id: string,
  action: AutomationDraftAction,
  session?: string,
  expected?: Partial<AutomationDefinition>,
) {
  // Confirming a draft always publishes the automation as enabled, regardless
  // of the definition stored beside the pending draft.
  const expectedDefinition = action === 'confirm' && expected
    ? { ...expected, enabled: true }
    : expected;
  const result = await reconcileMutation<
    AutomationOk & { id?: string },
    DraftActionReadback
  >({
    write: () => request<AutomationOk & { id?: string }>(
      '/api/automations/drafts/action',
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ id, action, ...(session ? { session } : {}) }),
        signal: AbortSignal.timeout(15000),
      },
      'Could not update the automation draft',
    ),
    readback: (signal) => action === 'confirm' && expectedDefinition
      ? readCreatedAutomationState(expectedDefinition, signal)
      : readDraftState(id, session, signal),
    verify: (state) => {
      if (state.kind === 'draft') {
        if (state.present) return 'not-applied';
        // A vanished draft proves a terminal action; only cancel is fully
        // identified by that evidence alone.
        return action === 'cancel' ? 'applied' : 'unverifiable';
      }
      if (!expectedDefinition) return 'unverifiable';
      return verifyCreatedAutomation(state, expectedDefinition);
    },
  });
  const response = result.reconciled
    ? action === 'confirm'
      ? { ok: true, id: readbackCreatedAutomationId(result.state, expectedDefinition) }
      : { ok: true }
    : result.response;
  if (!response.ok) throw automationFailure(response, 'Could not update the automation draft');
  return response;
}

function readbackCreatedAutomationId(
  state: DraftActionReadback,
  expected: Partial<AutomationDefinition> | undefined,
): string | undefined {
  if (state.kind === 'draft' || !expected) return undefined;
  return createdAutomationId(state, expected);
}
