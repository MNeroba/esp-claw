/**
 * Restart-lifetime verification (UI-02).
 *
 * A successful HTTP response is not proof that the device rebooted: during a
 * delayed restart the old server can keep answering 200 with the same boot ID.
 * Only a usable status carrying a *different* non-empty boot ID confirms the
 * new lifetime. This module owns that decision and the bounded poll loop so it
 * can be exercised without a browser.
 */
import { HttpError, type StatusInfo } from '../api/client';

/** Overall window for confirming a restart (matches the overlay copy). */
export const RESTART_DEADLINE_MS = 30_000;
/** Delay after POST /api/restart before the first status probe. */
export const RESTART_COOLDOWN_MS = 5_000;
/** Gap between probes while the old server is still answering. */
export const RESTART_POLL_INTERVAL_MS = 2_000;
/** Upper bound for one /api/status request, further clamped by the deadline. */
export const RESTART_ATTEMPT_TIMEOUT_MS = 5_000;

/** Reasons an individual probe did not prove a new lifetime. */
export type RestartStatusFailure =
  | { kind: 'old-lifetime'; bootId: string }
  | { kind: 'missing-boot-id' }
  | { kind: 'malformed-status'; reason: string };

export type RestartStatusVerdict =
  | RestartStatusFailure
  | { kind: 'new-lifetime'; status: StatusInfo; bootId: string };

export type RestartPollFailure =
  | RestartStatusFailure
  | { kind: 'request-failed'; error: Error }
  | { kind: 'request-timeout' };

export type RestartPollOutcome =
  | { kind: 'confirmed'; status: StatusInfo; bootId: string; attempts: number }
  | { kind: 'timeout'; attempts: number; lastFailure: RestartPollFailure | null }
  | { kind: 'auth-required'; error: Error; attempts: number }
  | { kind: 'cancelled'; attempts: number }
  | { kind: 'unverifiable-previous'; attempts: 0 };

export type RestartStatusFetcher = (signal: AbortSignal) => Promise<unknown>;

export type RestartPollOptions = {
  /** Boot ID observed before POST /api/restart. Must be non-empty. */
  previousBootId: string;
  /** Absolute deadline (`Date.now()` domain) shared by all attempts. */
  deadlineAt: number;
  /** Stops the loop when the overlay is closed or the component unmounts. */
  signal: AbortSignal;
  fetchStatus: RestartStatusFetcher;
  /** Test seams; production uses the wall clock and global timers. */
  now?: () => number;
  sleep?: (ms: number, signal: AbortSignal) => Promise<void>;
  attemptTimeoutMs?: number;
};

const STATUS_SECTIONS = [
  'device',
  'memory',
  'processor',
  'storage',
  'network',
  'llm',
  'agent',
] as const;

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value);
}

function isNonEmptyString(value: unknown): value is string {
  return typeof value === 'string' && value.trim().length > 0;
}

function isFiniteNumber(value: unknown): value is number {
  return typeof value === 'number' && Number.isFinite(value);
}

function hasNonNullField(value: unknown): boolean {
  return (
    isRecord(value) && Object.values(value).some((field) => field !== null && field !== undefined)
  );
}

/**
 * A response is usable only when it can actually drive the UI: a boot ID plus
 * either collector metadata, a legacy uptime marker, or one populated section.
 * A bare `{ "boot_id": "…" }` from a half-initialised server must never close
 * the restart overlay. Legacy v1 responses without sections still pass through
 * `updated_uptime_ms`.
 */
export function isUsableStatus(value: unknown): value is StatusInfo {
  if (!isRecord(value) || !isNonEmptyString(value.boot_id)) return false;
  const snapshot = value.snapshot;
  if (
    isRecord(snapshot) &&
    (isFiniteNumber(snapshot.captured_uptime_ms) || isFiniteNumber(snapshot.age_ms))
  ) {
    return true;
  }
  if (isFiniteNumber(value.updated_uptime_ms)) return true;
  return STATUS_SECTIONS.some((section) => hasNonNullField(value[section]));
}

/**
 * Decide whether one `/api/status` payload confirms a new lifetime. The old
 * boot is rejected before shape checks so a delayed server cannot succeed even
 * if its payload is otherwise complete; a different boot ID still needs a
 * usable payload before it is accepted.
 */
export function classifyRestartStatus(
  payload: unknown,
  previousBootId: string,
): RestartStatusVerdict {
  if (!isRecord(payload)) {
    return { kind: 'malformed-status', reason: 'not-an-object' };
  }
  if (!isNonEmptyString(payload.boot_id)) {
    return { kind: 'missing-boot-id' };
  }
  const bootId = payload.boot_id.trim();
  const previous = previousBootId.trim();
  if (bootId === previous) return { kind: 'old-lifetime', bootId };
  if (!isUsableStatus(payload)) {
    return { kind: 'malformed-status', reason: 'incomplete-status' };
  }
  return { kind: 'new-lifetime', status: payload, bootId };
}

type AttemptResult =
  | { kind: 'verdict'; verdict: RestartStatusVerdict }
  | { kind: 'failure'; failure: RestartPollFailure }
  | { kind: 'auth-required'; error: Error }
  | { kind: 'cancelled' };

function asError(error: unknown): Error {
  return error instanceof Error ? error : new Error(String(error));
}

function defaultSleep(ms: number, signal: AbortSignal): Promise<void> {
  return new Promise<void>((resolve, reject) => {
    if (signal.aborted) {
      reject(new DOMException('Aborted', 'AbortError'));
      return;
    }
    const onAbort = () => {
      clearTimeout(timer);
      reject(new DOMException('Aborted', 'AbortError'));
    };
    const timer = setTimeout(() => {
      signal.removeEventListener('abort', onAbort);
      resolve();
    }, ms);
    signal.addEventListener('abort', onAbort, { once: true });
  });
}

/** One bounded request. The parent signal wins over the per-attempt timer. */
async function fetchAttempt(
  fetchStatus: RestartStatusFetcher,
  previousBootId: string,
  timeoutMs: number,
  parent: AbortSignal,
): Promise<AttemptResult> {
  if (parent.aborted) return { kind: 'cancelled' };

  const controller = new AbortController();
  const abortFromParent = () => controller.abort();
  parent.addEventListener('abort', abortFromParent, { once: true });
  const timer = setTimeout(() => controller.abort(), timeoutMs);

  try {
    const payload = await fetchStatus(controller.signal);
    if (parent.aborted) return { kind: 'cancelled' };
    return { kind: 'verdict', verdict: classifyRestartStatus(payload, previousBootId) };
  } catch (error) {
    if (parent.aborted) return { kind: 'cancelled' };
    if (controller.signal.aborted) {
      return { kind: 'failure', failure: { kind: 'request-timeout' } };
    }
    // The device drops the browser's RAM-only session on reboot, so a 401 is
    // terminal for verification: no amount of retrying can read the boot ID.
    if (error instanceof HttpError && error.status === 401) {
      return { kind: 'auth-required', error };
    }
    if (error instanceof SyntaxError) {
      return {
        kind: 'failure',
        failure: { kind: 'malformed-status', reason: 'invalid-json' },
      };
    }
    return { kind: 'failure', failure: { kind: 'request-failed', error: asError(error) } };
  } finally {
    clearTimeout(timer);
    parent.removeEventListener('abort', abortFromParent);
  }
}

/**
 * Poll `/api/status` until a usable status with a new boot ID arrives, the
 * overall deadline expires, the session expires, or the caller aborts.
 * Attempts are bounded by both the 5 s request cap and the remaining deadline.
 */
export async function pollRestartLifetime(
  options: RestartPollOptions,
): Promise<RestartPollOutcome> {
  const previousBootId = options.previousBootId.trim();
  if (!previousBootId) return { kind: 'unverifiable-previous', attempts: 0 };

  const now = options.now ?? Date.now;
  const sleep = options.sleep ?? defaultSleep;
  const attemptTimeoutMs = options.attemptTimeoutMs ?? RESTART_ATTEMPT_TIMEOUT_MS;
  let attempts = 0;
  let lastFailure: RestartPollFailure | null = null;

  while (!options.signal.aborted) {
    const remaining = options.deadlineAt - now();
    if (remaining <= 0) return { kind: 'timeout', attempts, lastFailure };

    attempts += 1;
    const attempt = await fetchAttempt(
      options.fetchStatus,
      previousBootId,
      Math.min(attemptTimeoutMs, remaining),
      options.signal,
    );
    if (attempt.kind === 'cancelled') return { kind: 'cancelled', attempts };
    if (attempt.kind === 'auth-required') {
      return { kind: 'auth-required', error: attempt.error, attempts };
    }
    if (attempt.kind === 'verdict') {
      if (attempt.verdict.kind === 'new-lifetime') {
        return {
          kind: 'confirmed',
          status: attempt.verdict.status,
          bootId: attempt.verdict.bootId,
          attempts,
        };
      }
      lastFailure = attempt.verdict;
    } else {
      lastFailure = attempt.failure;
    }

    if (options.signal.aborted) return { kind: 'cancelled', attempts };
    const remainingAfter = options.deadlineAt - now();
    if (remainingAfter <= 0) return { kind: 'timeout', attempts, lastFailure };
    try {
      await sleep(Math.min(RESTART_POLL_INTERVAL_MS, remainingAfter), options.signal);
    } catch {
      return { kind: 'cancelled', attempts };
    }
  }

  return { kind: 'cancelled', attempts };
}
