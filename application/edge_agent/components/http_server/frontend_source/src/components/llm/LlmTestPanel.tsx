/**
 * Provider diagnostics panel used by the LLM settings page.
 *
 * Runs one `/api/llm/test` job at a time, polls it to a terminal state, renders
 * the per-stage result (`stages[]`) and can cancel a running job through
 * `DELETE /api/llm/test?id=…`. Polling stops on terminal status and on unmount.
 */
import { For, Show, createSignal, onCleanup, type Component } from 'solid-js';
import { t, type TKey } from '../../i18n';
import {
  LLM_TEST_POLL_MAX_RETRIES,
  LlmTestError,
  cancelLlmTest,
  fetchLlmTest,
  isLlmTestTerminal,
  llmTestDeadlineMs,
  llmTestErrorKind,
  startLlmTest,
  watchLlmTest,
  type LlmTestErrorKind,
  type LlmTestKind,
  type LlmTestResult,
  type LlmTestStage,
  type LlmTestStageStatus,
  type LlmTestConfig,
} from '../../api/client';
import { formatCost, formatCount, formatDuration, formatText, formatBytes } from '../../utils/format';
import { providerLabel, TONE_STATUS_TEXT, type Tone } from '../../utils/status';
import { Button } from '../ui/Button';
import { Identifier, InfoCard, InfoGrid, StatList, StatusText } from '../status/primitives';

const tr = (key: TKey) => t(key) as string;

const STAGE_LABEL_KEYS: Record<string, TKey> = {
  transport: 'llmTestStageTransport',
  authentication: 'llmTestStageAuth',
  api: 'llmTestStageApi',
  model_response: 'llmTestStageModelResponse',
  tools: 'llmTestStageTools',
  vision: 'llmTestStageVision',
};

const STAGE_STATUS: Record<LlmTestStageStatus, { key: TKey; tone: Tone }> = {
  passed: { key: 'llmTestStagePassed', tone: 'good' },
  failed: { key: 'llmTestStageFailed', tone: 'bad' },
  skipped: { key: 'llmTestStageSkipped', tone: 'muted' },
};

function stageLabel(stage: LlmTestStage): string {
  const key = STAGE_LABEL_KEYS[stage.id];
  return key ? tr(key) : stage.id;
}

function statusLabel(status: LlmTestResult['status'] | null | undefined): string {
  switch (status) {
    case 'queued':
      return tr('llmTestStatusQueued');
    case 'running':
      return tr('llmTestStatusRunning');
    case 'completed':
      return tr('llmTestStatusCompleted');
    case 'cancelled':
      return tr('llmTestStatusCancelled');
    case 'timeout':
      return tr('llmTestStatusTimeout');
    case 'error':
      return tr('llmTestStatusError');
    default:
      return tr('statusNoData');
  }
}

function statusTone(result: LlmTestResult | null): Tone {
  if (!result) return 'muted';
  if (result.status === 'completed') return result.ok ? 'good' : 'bad';
  if (result.status === 'cancelled') return 'muted';
  if (result.status === 'error' || result.status === 'timeout') return 'bad';
  return 'neutral';
}

/** Localized one-line summary; the provider text stays as secondary detail. */
function summaryLabel(result: LlmTestResult): string {
  if (result.status === 'completed') {
    return result.ok ? tr('llmTestPassed') : tr('llmTestFailedHint');
  }
  return statusLabel(result.status);
}

export type LlmTestPanelProps = {
  config: () => LlmTestConfig;
  modelReady: () => boolean;
  toolsEnabled: () => boolean;
  visionEnabled: () => boolean;
};

const ERROR_KEYS: Record<LlmTestErrorKind, TKey> = {
  timeout: 'llmTestErrorTimeout',
  network: 'llmTestErrorNetwork',
  server: 'llmTestErrorServer',
  deadline: 'llmTestErrorDeadline',
  cancelled: 'llmTestCancelled',
  busy: 'llmTestErrorBusy',
};

export const LlmTestPanel: Component<LlmTestPanelProps> = (props) => {
  const [running, setRunning] = createSignal<LlmTestKind | null>(null);
  const [jobId, setJobId] = createSignal<number | null>(null);
  const [result, setResult] = createSignal<LlmTestResult | null>(null);
  const [error, setError] = createSignal<string | null>(null);
  const [cancelling, setCancelling] = createSignal(false);
  const [elapsedMs, setElapsedMs] = createSignal(0);
  const [retrying, setRetrying] = createSignal(0);

  let ticker: number | undefined;
  let controller: AbortController | undefined;
  let disposed = false;

  const stopTicker = () => {
    if (ticker !== undefined) {
      window.clearInterval(ticker);
      ticker = undefined;
    }
  };

  const settle = (next: LlmTestResult) => {
    setResult(next);
    setRunning(null);
    setRetrying(0);
    stopTicker();
  };

  const showError = (kind: LlmTestErrorKind) => {
    setError(tr(ERROR_KEYS[kind]));
    setRunning(null);
    setRetrying(0);
    stopTicker();
  };

  /** One last best-effort read so a deadline still shows what the device knows. */
  const finalSnapshot = async (id: number) => {
    try {
      const last = await fetchLlmTest(id);
      if (!disposed) settle(last);
    } catch {
      /* keep the localized error already shown */
    }
  };

  const run = async (check: LlmTestKind) => {
    if (running()) return;
    const startedAt = Date.now();
    setRunning(check);
    setJobId(null);
    setResult(null);
    setError(null);
    setElapsedMs(0);
    setRetrying(0);
    stopTicker();
    ticker = window.setInterval(() => setElapsedMs(Date.now() - startedAt), 1000);

    const deadlineMs = llmTestDeadlineMs(props.config(), check);
    controller?.abort();
    controller = new AbortController();
    const signal = controller.signal;

    let id: number | null = null;
    try {
      const job = await startLlmTest(check, props.config());
      id = job.job_id;
      if (disposed) return;
      setJobId(job.job_id);
      const next = await watchLlmTest(job.job_id, {
        deadlineMs,
        signal,
        onProgress: (current) => {
          if (!disposed) setResult(current);
        },
        onRetry: (attempt) => {
          if (!disposed) setRetrying(attempt);
        },
      });
      if (!disposed) settle(next);
    } catch (err) {
      if (disposed) return;
      const kind = llmTestErrorKind(err);
      if (err instanceof LlmTestError && err.kind === 'cancelled') {
        showError('cancelled');
        return;
      }
      showError(kind);
      if (kind === 'deadline' && id !== null) await finalSnapshot(id);
    }
  };

  const cancel = async () => {
    const id = jobId();
    if (id === null || cancelling()) return;
    setCancelling(true);
    controller?.abort();
    try {
      await cancelLlmTest(id);
      const next = await fetchLlmTest(id);
      if (!disposed) settle(next);
    } catch (err) {
      if (!disposed) {
        setError(llmTestErrorKind(err) === 'network' ? tr('llmTestErrorNetwork') : tr('llmTestCancelFailed'));
        setRunning(null);
        stopTicker();
      }
    } finally {
      if (!disposed) setCancelling(false);
    }
  };

  onCleanup(() => {
    disposed = true;
    controller?.abort();
    stopTicker();
  });

  const stages = () => result()?.stages ?? [];

  return (
    <section class="flex flex-col gap-2 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] p-3">
      <h3 class="m-0 text-sm font-semibold text-[var(--color-text-primary)]">{tr('llmTestTitle')}</h3>
      <div class="flex flex-wrap gap-2">
        <Button
          size="sm"
          variant="secondary"
          disabled={running() !== null || !props.modelReady()}
          onClick={() => void run('connection')}
        >
          {running() === 'connection' ? tr('llmTestRunning') : tr('llmTestConnection')}
        </Button>
        <Button
          size="sm"
          variant="secondary"
          disabled={running() !== null || !props.modelReady() || !props.toolsEnabled()}
          onClick={() => void run('tools')}
        >
          {running() === 'tools' ? tr('llmTestRunning') : tr('llmTestTools')}
        </Button>
        <Button
          size="sm"
          variant="secondary"
          disabled={running() !== null || !props.modelReady() || !props.visionEnabled()}
          onClick={() => void run('vision')}
        >
          {running() === 'vision' ? tr('llmTestRunning') : tr('llmTestVision')}
        </Button>
        <Show when={running() !== null}>
          <Button size="sm" variant="secondary" disabled={cancelling()} onClick={() => void cancel()}>
            {tr('llmTestCancel')}
          </Button>
        </Show>
      </div>

      <Show when={running() !== null}>
        <div class="flex flex-wrap items-center gap-x-3 gap-y-1 text-xs text-[var(--color-text-secondary)]" role="status">
          <span>{running() === 'connection' ? tr('llmTestConnection') : running() === 'tools' ? tr('llmTestTools') : tr('llmTestVision')}</span>
          <span class="text-[var(--color-text-muted)]">·</span>
          <span>{result()?.status === 'queued' ? tr('llmTestPhaseQueued') : tr('llmTestPhaseRunning')}</span>
          <span class="text-[var(--color-text-muted)]">·</span>
          <span class="tabular-nums">{formatDuration(elapsedMs())}</span>
          <Show when={retrying() > 0}>
            <span class="text-[var(--color-warning,#f5a524)]">
              {tr('llmTestRetrying')} {retrying()}/{LLM_TEST_POLL_MAX_RETRIES}
            </span>
          </Show>
        </div>
      </Show>
      <Show when={error()}>
        <p class="m-0 text-sm text-[var(--color-danger)] status-wrap" role="alert">
          {error()}
        </p>
      </Show>

      <Show when={isLlmTestTerminal(result()) ? result() : null}>
        {(value) => (
          <div class="flex flex-col gap-2">
            <p
              class={['m-0 text-sm status-wrap', TONE_STATUS_TEXT[statusTone(value())]].join(' ')}
              role="status"
            >
              {summaryLabel(value())}
            </p>
            <Show when={(value().message ?? '').trim() && !value().ok}>
              <p class="m-0 text-xs text-[var(--color-text-muted)] status-wrap">
                {value().message}
              </p>
            </Show>
            <Show when={stages().length > 0}>
              <div class="flex flex-wrap gap-x-3 gap-y-1">
                <For each={stages()}>
                  {(stage) => (
                    <span class="inline-flex items-center gap-1.5">
                      <span class="text-[0.72rem] text-[var(--color-text-muted)]">{stageLabel(stage)}</span>
                      <StatusText
                        label={tr(STAGE_STATUS[stage.status]?.key ?? 'llmTestStageSkipped')}
                        tone={STAGE_STATUS[stage.status]?.tone ?? 'muted'}
                      />
                    </span>
                  )}
                </For>
              </div>
            </Show>
            <InfoGrid>
              <InfoCard
                label={tr('llmTestStatusLabel')}
                value={statusLabel(value().status)}
                tone={statusTone(value())}
              />
              <InfoCard label={tr('llmTestDuration')} value={formatDuration(value().duration_ms)} nowrap />
              <InfoCard
                label={tr('llmTestProvider')}
                value={providerLabel(value().provider_identity, null)}
                hint={value().provider_identity ?? undefined}
              />
              <InfoCard
                label={tr('llmTestModel')}
                value={<Identifier value={formatText(value().model)} />}
              />
              <InfoCard
                label={tr('llmTestTokens')}
                value={
                  <StatList
                    items={[
                      { label: tr('llmTestInputTokens'), value: formatCount(value().prompt_tokens) },
                      { label: tr('llmTestOutputTokens'), value: formatCount(value().completion_tokens) },
                      { label: tr('llmTestReasoningTokens'), value: formatCount(value().reasoning_tokens) },
                      { label: tr('llmTestTotal'), value: formatCount(value().total_tokens) },
                    ]}
                  />
                }
                span={2}
              />
              <Show when={value().cost_usd !== null && value().cost_usd !== undefined}>
                <InfoCard label={tr('llmTestCost')} value={formatCost(value().cost_usd)} nowrap />
              </Show>
              <Show when={value().psram_free_after_bytes !== null && value().psram_free_after_bytes !== undefined}>
                <InfoCard
                  label={tr('llmTestPsramFree')}
                  value={formatBytes(value().psram_free_after_bytes)}
                  nowrap
                />
              </Show>
              <Show
                when={
                  value().psram_largest_free_block_bytes !== null &&
                  value().psram_largest_free_block_bytes !== undefined
                }
              >
                <InfoCard
                  label={tr('llmTestPsramBlock')}
                  value={formatBytes(value().psram_largest_free_block_bytes)}
                  nowrap
                />
              </Show>
            </InfoGrid>
          </div>
        )}
      </Show>
    </section>
  );
};
