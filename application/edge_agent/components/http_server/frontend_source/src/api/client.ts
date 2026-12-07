import { hmac } from '@noble/hashes/hmac.js';
import { pbkdf2 } from '@noble/hashes/pbkdf2.js';
import { sha256 } from '@noble/hashes/sha2.js';
import { bytesToHex, hexToBytes } from '@noble/hashes/utils.js';

const TAR_BLOCK = 512;
const TAR_MAX_DEPTH = 3;
const TAR_MAX_FILES = 50;

type BlobBytes = Uint8Array<ArrayBuffer>;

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
  tg_bot_token: string;
  tg_admin_user_id: string;
  tg_send_reasoning: string;
  search_brave_key: string;
  search_provider: string;
  search_tavily_key: string;
  search_http_allowlist: string;
  enabled_cap_groups: string;
  llm_visible_cap_groups: string;
  enabled_lua_modules: string;
  time_timezone: string;
};

/** Server-side configuration groups (must stay in sync with
 * CONFIG_FIELDS in http_server_config_api.c). */
export type ConfigGroup = 'wifi' | 'llm' | 'im' | 'search' | 'capabilities' | 'skills' | 'time';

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
  ],
  im: [
    'tg_bot_token',
    'tg_admin_user_id',
    'tg_send_reasoning',
  ],
  search: [
    'search_provider',
    'search_brave_key',
    'search_tavily_key',
    'search_http_allowlist',
  ],
  capabilities: ['enabled_cap_groups', 'llm_visible_cap_groups'],
  skills: ['enabled_lua_modules'],
  time: ['time_timezone'],
};

/** Sensitive NVS fields masked on GET (must stay in sync with
 * is_sensitive_config_field() in http_server_config_api.c). */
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

export type StatusInfo = {
  boot_id: string;
  wifi_connected: boolean;
  ip: string;
  ap_active: boolean;
  ap_ssid: string;
  ap_ip: string;
  wifi_mode: string;
  storage_base_path: string;
  updated_uptime_ms: number | null;
  updated_unix_seconds: number | null;
  device: {
    board: string | null;
    soc: string | null;
    chip_revision: number | null;
    cores: number | null;
    cpu_frequency_mhz: number | null;
    firmware_version: string | null;
    git_version: string | null;
    git_commit: string | null;
    build_date: string | null;
    idf_version: string | null;
    uptime_seconds: number | null;
    reset_reason: string | null;
    system_time_unix: number | null;
    ntp_status: 'synced' | 'waiting' | 'disabled' | 'unavailable';
  };
  memory: {
    internal_ram: MemoryMetrics;
    psram: MemoryMetrics & { available: boolean };
  };
  processor: {
    frequency_mhz: number | null;
    task_count: number | null;
    temperature_celsius: number | null;
    core_load_percent: (number | null)[];
    load_percent: number | null;
  };
  storage: {
    flash_total_bytes: number | null;
    app_partition_bytes: number | null;
    app_partition_label: string | null;
    filesystem: {
      type: string | null;
      path: string | null;
      mounted: boolean;
      total_bytes: number | null;
      used_bytes: number | null;
      free_bytes: number | null;
      agent_memory_files_bytes: number | null;
      conversation_history_bytes: number | null;
    };
    partitions: {
      label: string;
      type: number;
      subtype: number;
      size_bytes: number;
      used_bytes: number | null;
    }[];
  };
  network: {
    wifi_connected: boolean;
    ssid: string | null;
    ip: string | null;
    mac: string | null;
    gateway: string | null;
    dns: string | null;
    netmask: string | null;
    rssi_dbm: number | null;
    signal_quality_percent: number | null;
    channel: number | null;
    band: string | null;
    standard: string | null;
    reconnect_count: number | null;
    internet_connected: boolean | null;
    ap_active: boolean;
    ap_ssid?: string | null;
    ap_ip?: string | null;
  };
  llm: {
    provider: string | null;
    model: string | null;
    backend_type: string | null;
    supports_tools: boolean;
    supports_vision: boolean;
    last_request_status: 'success' | 'error' | 'never' | 'unavailable';
    last_success_unix_seconds: number | null;
    last_duration_ms: number | null;
    average_duration_ms: number | null;
    success_count: number | null;
    failure_count: number | null;
    last_error: string | null;
    tokens: {
      input_total: number | null;
      output_total: number | null;
      reasoning_total: number | null;
      total: number | null;
      last_input: number | null;
      last_output: number | null;
      last_reasoning: number | null;
    };
  };
  agent: {
    state: 'Idle' | 'Processing' | 'Waiting for LLM' | 'Executing Tool' | 'Error' | 'Unavailable';
    active_sessions: number | null;
    messages_processed: number | null;
    tool_calls: number | null;
    successful_operations: number | null;
    failed_operations: number | null;
    registered_tools: number | null;
    registered_skills: number | null;
    queue_size: number | null;
    scheduled_tasks: number | null;
    memory_status: string;
  };
  services: { name: string; status: 'Running' | 'Idle' | 'Disabled' | 'Error' | 'Unavailable' }[];
};

export type MemoryMetrics = {
  total_bytes: number | null;
  used_bytes: number | null;
  free_bytes: number | null;
  minimum_free_bytes: number | null;
  largest_free_block_bytes: number | null;
  used_percent: number | null;
  fragmentation_percent: number | null;
  fragmentation_warning: boolean | null;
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

export type LlmTestResult = {
  job_id: number;
  status: 'queued' | 'running' | 'completed';
  done: boolean;
  ok: boolean;
  check: LlmTestKind;
  message: string;
  duration_ms?: number;
  prompt_tokens?: number;
  completion_tokens?: number;
  reasoning_tokens?: number;
  total_tokens?: number;
  cost_usd?: number;
  psram_free_before_bytes?: number;
  psram_free_after_bytes?: number;
  psram_largest_free_block_bytes?: number;
};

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
};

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
        return new Error(parsed.error);
      }
    } catch {
      /* not JSON, return plain text */
    }
    return new Error(text);
  }
  return new Error(fallback);
}

async function request<T>(
  url: string,
  init: RequestInit | undefined,
  fallbackError: string,
): Promise<T> {
  const response = await fetch(url, {
    cache: 'no-store',
    ...init,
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

export function startLlmTest(check: LlmTestKind, config: LlmTestConfig) {
  return request<{ job_id: number }>('/api/llm/test', {
    method: 'POST',
    signal: AbortSignal.timeout(10000),
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ check, config }),
  }, 'Could not start LLM test');
}

export function fetchLlmTest(jobId: number) {
  return request<LlmTestResult>(`/api/llm/test?id=${jobId}`, {
    signal: AbortSignal.timeout(10000),
  }, 'Could not read LLM test result');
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

/** Partial save: only keys present in the patch are written; absent
 * keys remain untouched in NVS. */
export async function saveConfigPatch(patch: Partial<AppConfig>) {
  return request<{
    ok?: boolean;
    applied?: number;
    message?: string;
    error?: string;
  }>(
    '/api/config',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(patch),
    },
    'Failed to save config',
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

export async function fetchFileList(path: string, signal?: AbortSignal) {
  const data = await request<{ path: string; entries: FileEntry[] }>(
    '/api/files?path=' + encodeURIComponent(path),
    { signal },
    'Failed to load file list',
  );
  return data;
}

export async function fetchFileContent(path: string, options: { allowMissing?: boolean } = {}) {
  const response = await fetch('/files' + path, { cache: 'no-store' });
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
  return request<unknown>(
    '/api/files/upload?path=' + encodeURIComponent(path),
    { method: 'POST', body },
    'Failed to save file',
  );
}

export async function uploadFile(path: string, file: File) {
  return request<unknown>(
    '/api/files/upload?path=' + encodeURIComponent(path),
    { method: 'POST', body: file },
    'Failed to upload file',
  );
}

export async function createFolder(path: string, options: { recursive?: boolean } = {}) {
  const body: { path: string; recursive?: boolean } = { path };
  if (options.recursive) {
    body.recursive = true;
  }
  return request<unknown>(
    '/api/files/mkdir',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    },
    'Failed to create folder',
  );
}

export async function deletePath(path: string, options: { recursive?: boolean } = {}) {
  let url = '/api/files?path=' + encodeURIComponent(path);
  if (options.recursive) {
    url += '&recursive=1';
  }
  return request<unknown>(url, { method: 'DELETE' }, 'Failed to delete path');
}

function makeBlobBytes(size: number): BlobBytes {
  return new Uint8Array(new ArrayBuffer(size));
}

function tarHeader(name: string, size: number): BlobBytes {
  const buf = makeBlobBytes(TAR_BLOCK);
  const enc = new TextEncoder();
  const write = (offset: number, len: number, val: string) => {
    const bytes = enc.encode(val);
    buf.set(bytes.subarray(0, Math.min(bytes.length, len)), offset);
  };
  write(0, 100, name);
  write(100, 8, '0000644\0');
  write(108, 8, '0000000\0');
  write(116, 8, '0000000\0');
  write(124, 12, size.toString(8).padStart(11, '0') + '\0');
  write(136, 12, '00000000000\0');
  buf[156] = 48; // '0' = regular file
  // checksum placeholder (spaces)
  for (let i = 148; i < 156; i++) buf[i] = 32;
  let chksum = 0;
  for (const byte of buf) chksum += byte;
  write(148, 7, chksum.toString(8).padStart(6, '0') + '\0');
  buf[155] = 32;
  return buf;
}

type CollectedFile = { path: string; relativeName: string; size: number };

async function collectFiles(
  basePath: string,
  prefix: string,
  depth: number,
  result: CollectedFile[],
  signal?: AbortSignal,
): Promise<void> {
  if (depth > TAR_MAX_DEPTH || result.length >= TAR_MAX_FILES) return;
  signal?.throwIfAborted();
  const data = await fetchFileList(basePath, signal);
  for (const entry of data.entries ?? []) {
    signal?.throwIfAborted();
    if (result.length >= TAR_MAX_FILES) break;
    const name = prefix ? prefix + '/' + entry.name : entry.name;
    if (entry.is_dir) {
      await collectFiles(entry.path, name, depth + 1, result, signal);
    } else {
      result.push({ path: entry.path, relativeName: name, size: entry.size });
    }
  }
}

export async function downloadFolderTar(
  path: string,
  onProgress?: (done: number, total: number) => void,
  signal?: AbortSignal,
): Promise<Blob> {
  const files: CollectedFile[] = [];
  await collectFiles(path, '', 1, files, signal);
  if (files.length === 0) {
    throw new Error('No files found in directory');
  }

  const total = files.length;
  const parts: BlobPart[] = [];

  for (const [i, f] of files.entries()) {
    signal?.throwIfAborted();
    const resp = await fetch('/files' + f.path, { cache: 'no-store', signal });
    if (!resp.ok) throw new Error(`Failed to download ${f.path}`);
    const content: BlobBytes = new Uint8Array(await resp.arrayBuffer());

    parts.push(tarHeader(f.relativeName, content.length));
    parts.push(content);
    const pad = (TAR_BLOCK - (content.length % TAR_BLOCK)) % TAR_BLOCK;
    if (pad > 0) parts.push(makeBlobBytes(pad));

    onProgress?.(i + 1, total);
  }

  parts.push(makeBlobBytes(TAR_BLOCK * 2));
  return new Blob(parts, { type: 'application/x-tar' });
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
  reply_channel: string;
  can_send: boolean;
  run_state: 'idle' | 'queued' | 'running';
};
export type WebImSessionPage = { items: WebImSession[]; has_more: boolean; next_cursor: number; boot_id: string };
export type WebImHistory = { delivery_state?: string; messages: WebImMessage[]; total: number; revision: number; has_more: boolean; next_before: number; run_state: WebImSession['run_state']; boot_id: string };

export function fetchWebimSessions(source = 'all', cursor = 0) {
  return request<WebImSessionPage>(`/api/webim/sessions?source=${encodeURIComponent(source)}&cursor=${cursor}`, { signal: AbortSignal.timeout(10000) }, 'Could not load conversations');
}
export function fetchWebimSession(id: string) {
  return request<WebImSession>(`/api/webim/sessions/${encodeURIComponent(id)}`, { signal: AbortSignal.timeout(10000) }, 'Conversation unavailable');
}
export function fetchWebimHistory(id: string, before = 0) {
  return request<WebImHistory>(`/api/webim/sessions/${encodeURIComponent(id)}/messages?before=${before}`, { signal: AbortSignal.timeout(10000) }, 'Could not load history');
}
export function createWebimSession() {
  return request<WebImSession>('/api/webim/sessions', { method: 'POST' }, 'Could not create conversation');
}
export function renameWebimSession(id: string, title: string) {
  return request<WebImSession>(`/api/webim/sessions/${encodeURIComponent(id)}`, { method: 'PATCH', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ title }) }, 'Could not rename conversation');
}
export function deleteWebimSession(id: string) {
  return request<{ ok: boolean }>(`/api/webim/sessions/${encodeURIComponent(id)}`, { method: 'DELETE' }, 'Could not delete conversation');
}
export function sendWebimMessage(session: string, messageId: string, text: string, files: string[] = []) {
  return request<{ run_id: number; boot_id: string }>('/api/webim/send', {
    method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ session, client_message_id: messageId, text, files }),
    signal: AbortSignal.timeout(15000),
  }, 'Could not send message');
}
