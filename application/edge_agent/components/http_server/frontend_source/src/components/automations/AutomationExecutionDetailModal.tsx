import { LoaderCircle, RotateCcw, XCircle } from 'lucide-solid';
import { createEffect, createSignal, on, onCleanup, Show, type Component } from 'solid-js';

import {
  fetchAutomationExecution,
  retryAutomationDelivery,
  runAutomationAction,
  type AutomationDeliveryRetryResult,
  type AutomationExecution,
} from '../../api/client';
import { t, tf } from '../../i18n';
import {
  automationActionErrorText,
  automationErrorText,
  booleanLabel,
  formatDateTimeMs,
  isActiveExecution,
  isDeliveryWarning,
} from '../../utils/automations';
import { formatCount, formatDuration } from '../../utils/format';
import { Banner } from '../ui/Banner';
import { Button } from '../ui/Button';
import { Modal } from '../ui/Modal';
import { InfoCard, InfoGrid } from '../status/primitives';
import { requestConfirm } from '../../state/confirm';
import { pushToast } from '../../state/toast';
import {
  DeliveryBadge,
  ExecutionStateBadge,
  NotifiedBadge,
  StatusBadge,
} from './shared';

const DETAIL_POLL_MS = 5000;

type DetailProps = {
  open: boolean;
  executionId: string | null;
  seed: AutomationExecution | null;
  onClose: () => void;
  onCancelled?: () => void;
  onDeliveryRetried?: () => void;
};

export const AutomationExecutionDetailModal: Component<DetailProps> = (props) => {
  const [detail, setDetail] = createSignal<AutomationExecution | null>(null);
  const [loading, setLoading] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);
  const [cancelling, setCancelling] = createSignal(false);
  const [retrying, setRetrying] = createSignal(false);
  let requestSeq = 0;

  const load = async (quiet = false) => {
    const id = props.executionId;
    if (!id) return;
    const seq = ++requestSeq;
    if (!quiet) setLoading(true);
    setError(null);
    try {
      const response = await fetchAutomationExecution(id);
      if (seq !== requestSeq) return;
      setDetail(response);
    } catch (err) {
      if (seq !== requestSeq) return;
      setError(automationErrorText(err, t('automationsRequestFailed') as string));
    } finally {
      if (seq === requestSeq) setLoading(false);
    }
  };

  createEffect(
    on(
      () => [props.open, props.executionId] as const,
      () => {
        requestSeq++;
        if (!props.open) {
          setDetail(null);
          setError(null);
          return;
        }
        setDetail(props.seed);
        setError(null);
        if (props.executionId) void load();
      },
    ),
  );

  createEffect(() => {
    if (!props.open) return;
    const current = detail();
    if (!current || !isActiveExecution(current.state)) return;
    const timer = window.setInterval(() => {
      if (!document.hidden) void load(true);
    }, DETAIL_POLL_MS);
    onCleanup(() => window.clearInterval(timer));
  });

  const handleCancel = async () => {
    const current = detail();
    if (!current) return;
    setCancelling(true);
    try {
      await runAutomationAction('cancel', { execution_id: current.id });
      pushToast(t('automationsHistoryCancelRequested') as string, 'success');
      await load(true);
      props.onCancelled?.();
    } catch (err) {
      pushToast(
        tf('automationsActionFailed', {
          error: automationActionErrorText(err, 'cancel', t('automationsRequestFailed') as string),
        }),
        'error',
        5500,
      );
    } finally {
      setCancelling(false);
    }
  };

  const active = () => {
    const current = detail();
    return current ? isActiveExecution(current.state) : false;
  };

  const canRetryDelivery = () => detail()?.delivery_retryable === true;

  const deliveryRetryMessage = (result: AutomationDeliveryRetryResult): string => {
    switch (result.outcome) {
      case 'accepted':
        return t('automationsDeliveryRetryAccepted') as string;
      case 'expired':
        return tf('automationsDeliveryRetryExpired', { reason: result.reason });
      case 'unknown':
        return tf('automationsDeliveryRetryUnknown', { reason: result.reason });
      case 'refused':
      default:
        return tf('automationsDeliveryRetryRefused', { reason: result.reason });
    }
  };

  const handleRetryDelivery = async () => {
    const current = detail();
    if (!current || !current.delivery_retryable) return;
    const confirmed = await requestConfirm({
      title: t('automationsDeliveryRetryConfirmTitle') as string,
      message: tf('automationsDeliveryRetryConfirmMessage', {
        name: current.automation_name || current.automation_id,
      }),
      confirmLabel: t('automationsDeliveryRetryConfirm') as string,
      cancelLabel: t('automationsCancel') as string,
      tone: 'default',
    });
    if (!confirmed) return;
    setRetrying(true);
    try {
      const result = await retryAutomationDelivery(current.automation_id, current.id);
      pushToast(
        deliveryRetryMessage(result),
        result.outcome === 'accepted' ? 'success' : result.outcome === 'expired' ? 'info' : 'error',
        result.outcome === 'accepted' ? 3600 : 6000,
      );
      await load(true);
      props.onDeliveryRetried?.();
    } catch (err) {
      pushToast(
        tf('automationsDeliveryRetryRequestFailed', {
          error: automationErrorText(err, t('automationsRequestFailed') as string),
        }),
        'error',
        6000,
      );
    } finally {
      setRetrying(false);
    }
  };

  return (
    <Modal
      open={props.open}
      onClose={props.onClose}
      title={t('automationsHistoryDetailTitle') as string}
      subtitle={
        detail()?.automation_name ||
        props.seed?.automation_name ||
        (t('automationsHistoryDetailSubtitle') as string)
      }
      widthClass="w-full max-w-3xl max-h-[calc(100vh-2rem)]"
      actions={
        <>
          <Show when={canRetryDelivery()}>
            <Button
              variant="secondary"
              onClick={() => void handleRetryDelivery()}
              disabled={retrying() || cancelling()}
            >
              <Show when={retrying()} fallback={<RotateCcw class="h-4 w-4" />}>
                <LoaderCircle class="h-4 w-4 animate-spin" />
              </Show>
              {retrying()
                ? t('automationsDeliveryRetrying')
                : t('automationsDeliveryRetry')}
            </Button>
          </Show>
          <Show when={active()}>
            <Button variant="secondary" onClick={() => void handleCancel()} disabled={cancelling()}>
              <XCircle class={cancelling() ? 'h-4 w-4 animate-spin' : 'h-4 w-4'} />
              {t('automationsHistoryCancel')}
            </Button>
          </Show>
          <Button variant="primary" onClick={props.onClose}>
            {t('automationsHistoryClose')}
          </Button>
        </>
      }
    >
      <Show
        when={!loading() || detail()}
        fallback={
          <div class="flex items-center justify-center gap-2 px-5 py-16 text-[0.85rem] text-[var(--color-text-muted)]">
            <LoaderCircle class="h-4 w-4 animate-spin" />
            {t('automationsHistoryDetailLoading')}
          </div>
        }
      >
        <div class="flex flex-col gap-4 p-5">
          <Show when={error()}>
            <div class="flex flex-wrap items-center justify-between gap-2">
              <Banner kind="error" message={error() ?? undefined} class="min-w-0 flex-1" />
              <Button variant="secondary" size="sm" onClick={() => void load()}>
                {t('automationsRefresh')}
              </Button>
            </div>
          </Show>

          <Show when={detail()}>
            {(current) => (
              <>
                <div class="flex flex-wrap items-center gap-2">
                  <ExecutionStateBadge state={current().state} />
                  <Show when={current().delivery}>
                    <DeliveryBadge state={current().delivery} />
                  </Show>
                  <NotifiedBadge notified={current().notified} />
                  <Show when={current().changed}>
                    <StatusBadge
                      label={t('automationsHistoryChangedBadge') as string}
                      tone="warn"
                    />
                  </Show>
                  <Show when={isActiveExecution(current().state)}>
                    <span class="text-[0.74rem] text-[var(--color-text-muted)]">
                      {t('automationsHistoryRunningDetailHint')}
                    </span>
                  </Show>
                </div>

                <Show when={isDeliveryWarning(current().state, current().delivery)}>
                  <Banner
                    kind="warning"
                    message={t('automationsDeliveryWarning') as string}
                  />
                </Show>

                <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] p-3">
                  <div class="text-[0.7rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                    {t('automationsHistoryFieldSummary')}
                  </div>
                  <p class="m-0 mt-1 whitespace-pre-wrap break-words text-[0.85rem] leading-relaxed text-[var(--color-text-primary)]">
                    {current().summary || '—'}
                  </p>
                </div>

                <InfoGrid>
                  <InfoCard
                    label={t('automationsHistoryFieldAutomation') as string}
                    value={current().automation_name || current().automation_id}
                    span={2}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldExecutionId') as string}
                    value={current().id}
                    mono
                    span="full"
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldScheduled') as string}
                    value={formatDateTimeMs(current().scheduled_ms)}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldStarted') as string}
                    value={formatDateTimeMs(current().started_ms)}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldFinished') as string}
                    value={formatDateTimeMs(current().finished_ms)}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldDuration') as string}
                    value={current().duration_ms > 0 ? formatDuration(current().duration_ms) : '—'}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldEventId') as string}
                    value={current().event_id || '—'}
                    mono
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldRequestId') as string}
                    value={String(current().request_id)}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldIterations') as string}
                    value={formatCount(current().iterations)}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldToolCalls') as string}
                    value={formatCount(current().tool_calls)}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldTokens') as string}
                    value={`${formatCount(current().prompt_tokens)} / ${formatCount(current().completion_tokens)}`}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldChanged') as string}
                    value={booleanLabel(current().changed)}
                  />
                  <InfoCard
                    label={t('automationsHistoryFieldDelivery') as string}
                    value={
                      <Show when={current().delivery} fallback="—">
                        <DeliveryBadge state={current().delivery} />
                      </Show>
                    }
                  />
                  <Show when={(current().delivery_retries ?? 0) > 0}>
                    <InfoCard
                      label={t('automationsHistoryFieldDeliveryRetries') as string}
                      value={String(current().delivery_retries)}
                    />
                  </Show>
                  <InfoCard
                    label={t('automationsHistoryFieldHash') as string}
                    value={current().hash || '—'}
                    mono
                  />
                </InfoGrid>

                <Show when={current().error}>
                  <div>
                    <h4 class="m-0 mb-2 text-[0.72rem] font-bold uppercase tracking-[0.08em] text-[var(--color-danger)]">
                      {t('automationsHistoryError')}
                    </h4>
                    <Banner kind="error" message={current().error} />
                  </div>
                </Show>

                <div>
                  <h4 class="m-0 mb-2 text-[0.72rem] font-bold uppercase tracking-[0.08em] text-[var(--color-accent-soft)]">
                    {t('automationsHistoryResult')}
                  </h4>
                  <Show
                    when={current().result}
                    fallback={
                      <p class="m-0 rounded-[var(--radius-md)] border border-dashed border-[var(--color-border-subtle)] px-3 py-6 text-center text-[0.8rem] text-[var(--color-text-muted)]">
                        {t('automationsHistoryNoResult')}
                      </p>
                    }
                  >
                    <pre class="m-0 max-h-[420px] overflow-auto whitespace-pre-wrap break-words rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-black/25 p-3 font-mono text-[0.78rem] leading-relaxed text-[var(--color-text-secondary)]">
                      {current().result}
                    </pre>
                  </Show>
                </div>
              </>
            )}
          </Show>
        </div>
      </Show>
    </Modal>
  );
};
