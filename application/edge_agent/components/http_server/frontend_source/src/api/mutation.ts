/*
 * Bounded reconciliation for mutations whose HTTP outcome is unknown.
 *
 * A timeout, a lost connection or a 5xx response does not prove that the
 * device did not apply a mutation: the request may have been executed before
 * the acknowledgement was lost. Callers therefore perform exactly one
 * bounded readback of authoritative state and compare it with the intended
 * mutation. The mutation itself is never replayed automatically.
 */

/** One readback is enough; a stalled readback must not hold the UI forever. */
export const MUTATION_READBACK_TIMEOUT_MS = 8_000;

/**
 * Result of comparing authoritative state with the intended mutation.
 * `unverifiable` means the readback succeeded but cannot distinguish the
 * intended state from the previous one (for example a masked secret).
 */
export type ReadbackVerdict = 'applied' | 'not-applied' | 'unverifiable';

export type MutationFailureReason = 'not-applied' | 'readback-failed' | 'unverifiable';

export type MutationResult<TResponse, TState> =
  | { reconciled: false; response: TResponse }
  | { reconciled: true; state: TState };

export const MUTATION_NOT_APPLIED_MESSAGE = 'The device did not apply the change.';
export const MUTATION_UNKNOWN_MESSAGE =
  'The request outcome is unknown. Refresh the device state before retrying.';

/**
 * A mutation that was attempted but could not be confirmed.
 *
 * `failed` means the readback proved the mutation was not applied; `unknown`
 * means the readback itself failed or could not distinguish old and new
 * state. The original transport error is retained for diagnostics only.
 */
export class MutationOutcomeError extends Error {
  readonly outcome: 'failed' | 'unknown';
  readonly reason: MutationFailureReason;
  readonly originalError: unknown;
  readonly readbackError?: unknown;

  constructor(
    outcome: 'failed' | 'unknown',
    reason: MutationFailureReason,
    message: string,
    options: { cause?: unknown; readbackError?: unknown } = {},
  ) {
    super(message, { cause: options.cause });
    this.name = 'MutationOutcomeError';
    this.outcome = outcome;
    this.reason = reason;
    this.originalError = options.cause;
    this.readbackError = options.readbackError;
  }
}

/** True when an HTTP/fetch error leaves the persisted outcome uncertain. */
export function isAmbiguousWriteError(error: unknown): boolean {
  if (error === null || typeof error !== 'object') return false;
  const name = (error as { name?: unknown }).name;
  if (name === 'TimeoutError' || name === 'AbortError') return true;
  if (error instanceof TypeError) return true;
  const status = (error as { status?: unknown }).status;
  return typeof status === 'number' && status >= 500;
}

export type ReconcileMutationOptions<TResponse, TState> = {
  /** The single non-replayed mutation request. */
  write: () => Promise<TResponse>;
  /** One bounded read of the authoritative server state. */
  readback: (signal: AbortSignal) => Promise<TState>;
  /** Compare that state with the intended mutation. */
  verify: (state: TState) => ReadbackVerdict | Promise<ReadbackVerdict>;
  /** Readback bound; exported default is used when omitted. */
  timeoutMs?: number;
};

/**
 * Execute a mutation once. If the request outcome is ambiguous, read the
 * authoritative state once and either accept the applied mutation, report a
 * confirmed failure, or report an explicit unknown outcome.
 *
 * Confirmed HTTP errors (for example 4xx validation/conflict responses) keep
 * their original error object so existing callers retain their specific
 * handling. Only uncertain outcomes are reconciled.
 */
export async function reconcileMutation<TResponse, TState>(
  options: ReconcileMutationOptions<TResponse, TState>,
): Promise<MutationResult<TResponse, TState>> {
  let response: TResponse;
  try {
    response = await options.write();
  } catch (error) {
    if (!isAmbiguousWriteError(error)) throw error;

    let state: TState;
    try {
      state = await boundedReadback(
        options.readback,
        options.timeoutMs ?? MUTATION_READBACK_TIMEOUT_MS,
      );
    } catch (readbackError) {
      throw new MutationOutcomeError('unknown', 'readback-failed', MUTATION_UNKNOWN_MESSAGE, {
        cause: error,
        readbackError,
      });
    }

    let verdict: ReadbackVerdict;
    try {
      verdict = await options.verify(state);
    } catch (verifyError) {
      throw new MutationOutcomeError('unknown', 'unverifiable', MUTATION_UNKNOWN_MESSAGE, {
        cause: error,
        readbackError: verifyError,
      });
    }

    if (verdict === 'applied') return { reconciled: true, state };
    if (verdict === 'not-applied') {
      throw new MutationOutcomeError('failed', 'not-applied', MUTATION_NOT_APPLIED_MESSAGE, {
        cause: error,
      });
    }
    throw new MutationOutcomeError('unknown', 'unverifiable', MUTATION_UNKNOWN_MESSAGE, {
      cause: error,
    });
  }
  return { reconciled: false, response };
}

export type UnidentifiableCreateOptions<TResponse> = {
  /** The single non-replayed create request. */
  write: () => Promise<TResponse>;
  /** One bounded read used only to bound the reconciliation wait. */
  readback: (signal: AbortSignal) => Promise<unknown>;
  /** Readback bound; exported default is used when omitted. */
  timeoutMs?: number;
};

/**
 * Execute a create-like mutation whose new object exposes no identifier the
 * UI can search for (for example a title-less, message-less Web IM session
 * that the catalog omits). An ambiguous outcome still performs exactly one
 * bounded readback, but it is always reported as an explicit unknown:
 * "not applied" could make the caller create a duplicate, while "applied"
 * would claim a state the user cannot find or verify.
 */
export async function reconcileUnidentifiableCreate<TResponse>(
  options: UnidentifiableCreateOptions<TResponse>,
): Promise<TResponse> {
  let response: TResponse;
  try {
    response = await options.write();
  } catch (error) {
    if (!isAmbiguousWriteError(error)) throw error;

    try {
      await boundedReadback(
        options.readback,
        options.timeoutMs ?? MUTATION_READBACK_TIMEOUT_MS,
      );
    } catch (readbackError) {
      throw new MutationOutcomeError('unknown', 'readback-failed', MUTATION_UNKNOWN_MESSAGE, {
        cause: error,
        readbackError,
      });
    }
    throw new MutationOutcomeError('unknown', 'unverifiable', MUTATION_UNKNOWN_MESSAGE, {
      cause: error,
    });
  }
  return response;
}

/**
 * Run the readback with a hard deadline even if its implementation ignores
 * the signal (for example a hung mocked request). The signal still cancels
 * the underlying fetch where supported.
 */
async function boundedReadback<T>(
  readback: (signal: AbortSignal) => Promise<T>,
  timeoutMs: number,
): Promise<T> {
  const controller = new AbortController();
  let timer: ReturnType<typeof setTimeout> | undefined;
  const timeout = new Promise<never>((_resolve, reject) => {
    timer = setTimeout(() => {
      controller.abort();
      reject(new Error('Mutation readback timed out'));
    }, timeoutMs);
  });

  const pending = readback(controller.signal);
  // The race below observes the rejection; this handler only prevents an
  // unhandled rejection if a non-cooperative readback rejects after the race.
  void pending.catch(() => undefined);

  try {
    return await Promise.race([pending, timeout]);
  } finally {
    if (timer !== undefined) clearTimeout(timer);
  }
}
