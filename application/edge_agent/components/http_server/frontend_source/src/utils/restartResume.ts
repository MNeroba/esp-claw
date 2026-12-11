/**
 * Post-login resumption of restart verification (UI-02).
 *
 * When the restart poll loses the administrator session it stops and stores a
 * bounded intent (see `state/restartIntent`). After the user signs in again,
 * this module consumes that intent once and reruns the *same* bounded poll,
 * using the original deadline. It never requests another restart: the only
 * effect is status reads through the injected fetcher.
 */
import type { StatusInfo } from '../api/client';
import { consumeRestartIntent, restartIntentState } from '../state/restartIntent';
import type { TabId } from '../state/dirty';
import {
  pollRestartLifetime,
  type RestartPollFailure,
  type RestartStatusFetcher,
} from './restartPoll';

export type RestartResumeResult =
  | { kind: 'none' }
  | { kind: 'stale' }
  | {
      kind: 'confirmed';
      status: StatusInfo;
      bootId: string;
      attempts: number;
      targetTab: TabId | null;
    }
  | { kind: 'timeout'; attempts: number; lastFailure: RestartPollFailure | null }
  | { kind: 'auth-required'; error: Error; attempts: number }
  | { kind: 'cancelled'; attempts: number }
  | { kind: 'unverifiable-previous'; attempts: 0 };

export type RestartResumeOptions = {
  /** Aborted when the overlay is closed or the app unmounts. */
  signal: AbortSignal;
  /** Status read only; resumption never replays `POST /api/restart`. */
  fetchStatus: RestartStatusFetcher;
  /** Test seams; production uses the wall clock and global timers. */
  now?: () => number;
  sleep?: (ms: number, signal: AbortSignal) => Promise<void>;
  attemptTimeoutMs?: number;
};

/**
 * Consume the pending intent, if any, and run one bounded verification.
 *
 * `none` means there was nothing to resume (e.g. the normal flow already
 * succeeded). `stale` means the deadline expired before or at login: the
 * intent is cleared without any status request, so no loop and no late
 * success message can be produced.
 */
export async function resumePendingRestart(
  options: RestartResumeOptions,
): Promise<RestartResumeResult> {
  const now = options.now ?? Date.now;
  const state = restartIntentState(now());
  if (state.status === 'none') return { kind: 'none' };
  if (state.status === 'expired') return { kind: 'stale' };

  // Consume before polling so concurrent login/visibility triggers cannot
  // start a second resumed verification.
  const intent = consumeRestartIntent(now());
  if (!intent) return { kind: 'stale' };

  const outcome = await pollRestartLifetime({
    previousBootId: intent.previousBootId,
    deadlineAt: intent.deadlineAt,
    signal: options.signal,
    fetchStatus: options.fetchStatus,
    now: options.now,
    sleep: options.sleep,
    attemptTimeoutMs: options.attemptTimeoutMs,
  });

  if (outcome.kind === 'confirmed') {
    return { ...outcome, targetTab: intent.targetTab };
  }
  return outcome;
}
