import { batch, createSignal } from 'solid-js';
import { createStore, reconcile } from 'solid-js/store';
import {
  GROUP_FIELDS,
  SECRET_CONFIG_FIELDS,
  fetchCapabilities,
  fetchConfigGroups,
  fetchLuaModules,
  fetchStatus,
  saveConfigPatch,
  type AppConfig,
  type CapabilityItem,
  type ConfigGroup,
  type LuaModuleItem,
  type StatusInfo,
} from '../api/client';

import { t } from '../i18n';
import type { TabId } from './dirty';
import { pushToast } from './toast';

/* ── Runtime status ─────────────────────────────────────────────────── */

const [status, setStatus] = createSignal<StatusInfo | null>(null);
export const appStatus = status;

const [connected, setConnected] = createSignal(false);
const [generation, setGeneration] = createSignal(0);
const [configError, setConfigError] = createSignal(false);
export const deviceConnected = connected;
export const configGeneration = generation;
export const configSyncError = configError;
let statusRequest: Promise<StatusInfo> | undefined;

const STATUS_TIMEOUT_MS = 4000;

function uptimeOf(snapshot: StatusInfo | null | undefined): number | null {
  if (!snapshot) return null;
  const uptime = snapshot.snapshot?.captured_uptime_ms ?? snapshot.updated_uptime_ms;
  return uptime === undefined ? null : uptime;
}

/** A response sampled before the data already on screen must never replace it. */
function isOlderSnapshot(next: StatusInfo, previous: StatusInfo | null): boolean {
  if (!previous) return false;
  const nextBoot = next.boot_id ?? null;
  const previousBoot = previous.boot_id ?? null;
  if (nextBoot !== null && previousBoot !== null && nextBoot !== previousBoot) return false;
  const nextUptime = uptimeOf(next);
  const previousUptime = uptimeOf(previous);
  if (nextUptime === null || previousUptime === null) return false;
  return nextUptime < previousUptime;
}

/** Let a caller stop waiting (unmount) without aborting the shared request. */
function waitForAbort<T>(promise: Promise<T>, signal?: AbortSignal): Promise<T> {
  if (!signal) return promise;
  const aborted = () => new DOMException('Aborted', 'AbortError');
  if (signal.aborted) return Promise.reject(aborted());
  return new Promise<T>((resolve, reject) => {
    const onAbort = () => reject(aborted());
    signal.addEventListener('abort', onAbort, { once: true });
    promise.then(resolve, reject).finally(() => signal.removeEventListener('abort', onAbort));
  });
}

/** Apply a status snapshot, rejecting stale samples. Returns whether it was applied. */
export function applyStatusSnapshot(next: StatusInfo): boolean {
  const previous = status();
  if (isOlderSnapshot(next, previous)) return false;
  const restarted = previous !== null && (previous.boot_id ?? '') !== (next.boot_id ?? '');
  batch(() => {
    if (!previous || restarted) restoreRestartFields(next.boot_id);
    setStatus(next);
    setConnected(true);
    if (restarted) invalidateConfig();
  });
  if (restarted) pushToast(t('deviceRestarted'), 'info', 8000);
  return true;
}

/**
 * Fetch `/api/status` once and share the result between concurrent callers.
 * The optional signal only stops the caller from waiting; the request itself is
 * deduplicated, aborted after a timeout, and never allowed to overwrite newer
 * data on screen.
 */
export function reloadStatus(signal?: AbortSignal): Promise<StatusInfo> {
  if (statusRequest) return waitForAbort(statusRequest, signal);

  const controller = new AbortController();
  const timeout = window.setTimeout(() => controller.abort(), STATUS_TIMEOUT_MS);

  const request = fetchStatus(controller.signal)
    .then((next) => {
      const applied = applyStatusSnapshot(next);
      return applied ? next : (status() ?? next);
    })
    .catch((err) => {
      // Only the shared request reaches this branch: a caller that stops waiting
      // (unmount) never aborts the request itself.
      setConnected(false);
      throw err;
    })
    .finally(() => {
      window.clearTimeout(timeout);
      statusRequest = undefined;
    });
  statusRequest = request;
  return waitForAbort(request, signal);
}

// Remount page state and reject responses belonging to an earlier device lifetime.
export function invalidateConfig() {
  batch(() => {
    pending.clear();
    failedGroups.clear();
    fieldWrites.clear();
    setConfigStore(reconcile({}));
    setLoadedGroups(new Set<ConfigGroup>());
    setConfigError(false);
    setCapabilities([]);
    setLuaModules([]);
    setGeneration((value) => value + 1);
  });
}

/* ── Capabilities & Lua modules ─────────────────────────────────────── */

const [capabilities, setCapabilities] = createSignal<CapabilityItem[]>([]);
const [luaModules, setLuaModules] = createSignal<LuaModuleItem[]>([]);
export const appCapabilities = capabilities;
export const appLuaModules = luaModules;

export async function reloadCapabilities() {
  const version = generation();
  const items = await fetchCapabilities();
  if (version === generation()) setCapabilities(items);
  return items;
}

export async function reloadLuaModules() {
  const version = generation();
  const items = await fetchLuaModules();
  if (version === generation()) setLuaModules(items);
  return items;
}

/* ── Partial configuration cache ────────────────────────────────────── */

const [configStore, setConfigStore] = createStore<Partial<AppConfig>>({});
const [loadedGroups, setLoadedGroups] = createSignal(new Set<ConfigGroup>());
const pending = new Map<ConfigGroup, Promise<void>>();

const failedGroups = new Set<ConfigGroup>();
const fieldWrites = new Map<keyof AppConfig, number>();

// Save acknowledges persistence. Boot-initialised consumers keep their old
// values. Remember original non-secret fields in memory so saving the original
// value again clears the warning. Only field names and boot ID survive reload.
const RESTART_KEY = 'esp-claw-pending-restart';
type ConfigKey = keyof AppConfig;
const [restartFields, setRestartFields] = createSignal(new Map<ConfigKey, string | undefined>());

function restoreRestartFields(bootId?: string | null) {
  const fields = new Map<ConfigKey, string | undefined>();
  try {
    const saved = JSON.parse(sessionStorage.getItem(RESTART_KEY) ?? 'null');
    if (bootId && saved?.bootId === bootId && Array.isArray(saved.fields)) {
      for (const key of saved.fields) if (restartTab(key)) fields.set(key, undefined);
    } else sessionStorage.removeItem(RESTART_KEY);
  } catch { /* Storage is optional. */ }
  setRestartFields(fields);
}

export function restartRequiredFor(tab: TabId) {
  return [...restartFields().keys()].some(key => restartTab(key) === tab);
}

function restartTab(key: keyof AppConfig): TabId | undefined {
  if (key === 'image_quality' || key === 'llm_default_image_max_bytes') return 'llm'; // Telegram reads these on boot.
  if (key === 'session_retention_days') return 'memory';
  const pages = { wifi: 'basic', time: 'system', im: 'im', memory: 'memory',
    search: 'webreq', mcp: 'webreq', capabilities: 'capabilities', skills: 'skills' } as const;
  for (const group of Object.keys(pages) as (keyof typeof pages)[]) {
    if (GROUP_FIELDS[group].includes(key)) return pages[group];
  }
}

function recordWrite(patch: Partial<AppConfig>) {
  const fields = new Map(restartFields());
  for (const key of Object.keys(patch) as ConfigKey[]) {
    fieldWrites.set(key, (fieldWrites.get(key) ?? 0) + 1);
    const previous = configStore[key];
    if (!restartTab(key) || previous === patch[key]) continue;
    if (!fields.has(key)) {
      fields.set(key, previous && SECRET_CONFIG_FIELDS.includes(key) ? undefined : previous);
    } else if (fields.get(key) === patch[key]) {
      fields.delete(key);
    }
  }
  setRestartFields(fields);
  const bootId = status()?.boot_id;
  if (bootId) {
    try { sessionStorage.setItem(RESTART_KEY, JSON.stringify({ bootId, fields: [...fields.keys()] })); }
    catch { /* Storage is optional. */ }
  }
}

export async function retryConfigSync() {
  await reloadStatus();
  await reloadConfigGroups([...failedGroups]);
}

export const appConfig = () => configStore;

export function isGroupLoaded(group: ConfigGroup) {
  return loadedGroups().has(group);
}

/** Load the requested groups if they are not already cached. Concurrent
 * callers share a single in-flight fetch per group. */
export async function ensureConfigGroups(groups: ConfigGroup[]): Promise<void> {
  const missing = Array.from(new Set(groups.filter((group) => !loadedGroups().has(group))));
  if (missing.length === 0) return;

  const toFetch = missing.filter((group) => !pending.has(group));

  if (toFetch.length > 0) {
    const task = reloadConfigGroups(toFetch).finally(() => {
      for (const group of toFetch) {
        if (pending.get(group) === task) pending.delete(group);
      }
    });
    for (const group of toFetch) pending.set(group, task);
  }

  await Promise.all(missing.map((group) => pending.get(group)).filter(Boolean) as Promise<void>[]);
}

/** Force-reload a set of groups, bypassing the cache. */
export async function reloadConfigGroups(groups: ConfigGroup[]): Promise<void> {
  if (groups.length === 0) return;
  const version = generation();
  const writesAtStart = new Map(fieldWrites);
  let data: Partial<AppConfig>;
  try {
    data = await fetchConfigGroups(groups);
  } catch (err) {
    if (version === generation()) {
      groups.forEach((group) => failedGroups.add(group));
      setConfigError(true);
    }
    throw err;
  }
  if (version !== generation()) throw new Error(t('deviceRestarted'));
  for (const key of Object.keys(data) as (keyof AppConfig)[]) {
    if (writesAtStart.get(key) !== fieldWrites.get(key)) delete data[key];
  }
  groups.forEach((group) => failedGroups.delete(group));
  setConfigError(failedGroups.size > 0);
  setConfigStore(data);
  setLoadedGroups((prev) => {
    const next = new Set(prev);
    groups.forEach((group) => next.add(group));
    return next;
  });
}

export async function saveConfig(patch: Partial<AppConfig>) {
  const version = generation();
  await reloadStatus();
  if (version !== generation() || configError()) throw new Error(t('configSyncFailed'));
  const result = await saveConfigPatch(patch);
  if (version !== generation()) throw new Error(t('deviceRestarted'));
  batch(() => {
    recordWrite(patch);
    setConfigStore(patch);
  });
  return result;
}
