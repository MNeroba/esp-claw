/**
 * Bounded, in-memory restart intent (UI-02).
 *
 * A reboot drops the RAM-only administrator session, so the restart poll can
 * answer 401 before it sees the new boot ID. The overlay then has to hand
 * control back to the sign-in page. This module keeps the minimum needed to
 * continue verification after a successful sign-in:
 *
 *   - the boot ID observed before `POST /api/restart`;
 *   - the original overall deadline (never extended);
 *   - the tab the restart was meant to return to, if any.
 *
 * The slot is deliberately a single module-level value, never localStorage or
 * sessionStorage: it disappears with the page and can only live inside the
 * restart window. It is consumed exactly once, cleared on close/success, and a
 * newer restart attempt replaces it.
 */
import { RESTART_DEADLINE_MS } from '../utils/restartPoll';
import type { TabId } from './dirty';

export type RestartIntent = Readonly<{
  /** Boot ID observed before the restart request; must be non-empty. */
  previousBootId: string;
  /** Absolute deadline (`Date.now()` domain) of the original 30 s window. */
  deadlineAt: number;
  /** Destination requested by the flow (Setup Wizard), if still valid. */
  targetTab: TabId | null;
}>;

export type RestartIntentInput = {
  previousBootId: string | null | undefined;
  deadlineAt: number | null | undefined;
  targetTab?: TabId | null;
};

export type RestartIntentState =
  | { status: 'none' }
  | { status: 'expired' }
  | { status: 'live'; intent: RestartIntent };

let pending: RestartIntent | null = null;

/**
 * Store or replace the single pending intent. Returns false when the input
 * cannot support verification (missing boot ID, invalid/past deadline); any
 * previous intent is discarded in that case so a stopped flow cannot leak.
 */
export function rememberRestartIntent(input: RestartIntentInput, now = Date.now()): boolean {
  pending = null;
  const bootId = typeof input.previousBootId === 'string' ? input.previousBootId.trim() : '';
  const deadlineAt = typeof input.deadlineAt === 'number' ? input.deadlineAt : Number.NaN;
  if (!bootId || !Number.isFinite(deadlineAt) || deadlineAt <= now) return false;
  pending = Object.freeze({
    previousBootId: bootId,
    // A caller can never stretch the documented restart window.
    deadlineAt: Math.min(deadlineAt, now + RESTART_DEADLINE_MS),
    targetTab: input.targetTab ?? null,
  });
  return true;
}

/**
 * Inspect the slot without consuming a live intent. An intent whose deadline
 * already passed is cleared and reported as expired.
 */
export function restartIntentState(now = Date.now()): RestartIntentState {
  if (!pending) return { status: 'none' };
  if (pending.deadlineAt <= now) {
    pending = null;
    return { status: 'expired' };
  }
  return { status: 'live', intent: pending };
}

/** Consume the live intent exactly once; expired or missing intents stay gone. */
export function consumeRestartIntent(now = Date.now()): RestartIntent | null {
  const state = restartIntentState(now);
  if (state.status !== 'live') return null;
  pending = null;
  return state.intent;
}

/** Forget the intent on manual close, a new restart, logout or unmount. */
export function clearRestartIntent(): void {
  pending = null;
}
