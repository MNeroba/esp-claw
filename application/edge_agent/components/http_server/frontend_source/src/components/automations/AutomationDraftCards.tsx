import { Check, LoaderCircle, Sparkles, X } from 'lucide-solid';
import { For, Show, type Component } from 'solid-js';

import type { AutomationDraft } from '../../api/client';
import { t, tf } from '../../i18n';
import {
  automationToolLabel,
  automationTypeLabel,
  deliveryChannelLabel,
  formatSchedule,
  notifyPolicyLabel,
} from '../../utils/automations';
import { formatCount, formatDuration } from '../../utils/format';
import { Button } from '../ui/Button';
import { StatusBadge } from './shared';

export type DraftFeedback = { kind: 'success' | 'error'; text: string };

type DraftCardsProps = {
  drafts: AutomationDraft[];
  busyId: string | null;
  feedback: Record<string, DraftFeedback>;
  onConfirm: (draft: AutomationDraft) => void;
  onCancel: (draft: AutomationDraft) => void;
};

const Meta: Component<{ label: string; value: string; title?: string }> = (props) => (
  <div class="min-w-0">
    <div class="text-[0.64rem] uppercase tracking-wide text-[var(--color-text-muted)]">
      {props.label}
    </div>
    <div
      class="break-words text-[0.76rem] leading-snug text-[var(--color-text-secondary)]"
      title={props.title ?? props.value}
    >
      {props.value}
    </div>
  </div>
);

function draftName(draft: AutomationDraft): string {
  return draft.def.name?.trim() || draft.id;
}

function draftDestination(draft: AutomationDraft): string {
  const delivery = draft.def.delivery;
  if (!delivery) return '—';
  const channel = deliveryChannelLabel(delivery.channel);
  return delivery.channel === 'telegram' && delivery.chat_id
    ? `${channel} · ${delivery.chat_id}`
    : channel;
}

function draftTools(draft: AutomationDraft): string {
  const tools = (draft.def.tools ?? []).filter(Boolean);
  return tools.length > 0 ? tools.join(', ') : (t('automationsDraftNoTools') as string);
}

/**
 * Compact inbox of natural-language automation drafts shown above the Web Chat
 * composer. It only renders; polling and confirmation live in WebImPage.
 */
export const AutomationDraftCards: Component<DraftCardsProps> = (props) => (
  <section
    class="flex max-h-[32dvh] min-h-0 flex-col overflow-hidden rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] sm:max-h-[42dvh]"
    aria-label={t('automationsDraftTitle') as string}
  >
    <header class="flex shrink-0 flex-wrap items-center justify-between gap-2 border-b border-[var(--color-border-subtle)] px-3 py-2">
      <div class="flex min-w-0 items-center gap-2 text-[0.72rem] font-semibold uppercase tracking-[0.08em] text-[var(--color-accent-soft)]">
        <Sparkles size={13} class="shrink-0" />
        <span class="truncate">{t('automationsDraftTitle')}</span>
        <span class="rounded-full bg-white/[0.06] px-1.5 py-0.5 text-[0.66rem] tabular-nums text-[var(--color-text-muted)]">
          {props.drafts.length}
        </span>
      </div>
      <span class="min-w-0 truncate text-[0.68rem] text-[var(--color-text-muted)]">
        {t('automationsDraftHint')}
      </span>
    </header>

    <div class="min-h-0 overflow-y-auto px-2 py-2">
      <For each={props.drafts}>
        {(draft) => {
          const busy = () => props.busyId === draft.id;
          const anyBusy = () => props.busyId !== null;
          const feedback = () => props.feedback[draft.id];
          return (
            <article class="mb-2 rounded-lg border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] p-3 last:mb-0">
              <div class="flex flex-wrap items-start justify-between gap-2">
                <div class="min-w-0 flex-1">
                  <div
                    class="truncate text-[0.86rem] font-semibold text-[var(--color-text-primary)]"
                    title={draftName(draft)}
                  >
                    {draftName(draft)}
                  </div>
                  <div class="mt-1 flex flex-wrap items-center gap-1.5">
                    <StatusBadge label={automationTypeLabel(draft.def.type)} tone="neutral" />
                    <Show when={draft.def.capability}>
                      <StatusBadge label={automationToolLabel(draft.def.capability)} tone="muted" />
                    </Show>
                  </div>
                </div>
                <div class="flex shrink-0 items-center gap-1.5">
                  <Button
                    variant="primary"
                    size="xs"
                    disabled={anyBusy()}
                    onClick={() => props.onConfirm(draft)}
                  >
                    <Show when={busy()} fallback={<Check size={13} />}>
                      <LoaderCircle size={13} class="animate-spin" />
                    </Show>
                    {t('automationsDraftConfirm')}
                  </Button>
                  <Button
                    variant="ghost"
                    size="xs"
                    disabled={anyBusy()}
                    onClick={() => props.onCancel(draft)}
                  >
                    <X size={13} />
                    {t('automationsDraftCancel')}
                  </Button>
                </div>
              </div>

              <Show when={draft.instruction?.trim()}>
                <div class="mt-2">
                  <div class="text-[0.64rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                    {t('automationsDraftInstruction')}
                  </div>
                  <p class="m-0 mt-0.5 max-h-24 overflow-y-auto whitespace-pre-wrap break-words rounded bg-white/[0.02] px-2 py-1.5 text-[0.78rem] leading-relaxed text-[var(--color-text-secondary)]">
                    {draft.instruction}
                  </p>
                </div>
              </Show>

              <div class="mt-2 grid grid-cols-2 gap-x-3 gap-y-1.5 sm:grid-cols-3">
                <Meta
                  label={t('automationsDraftSchedule') as string}
                  value={formatSchedule(draft.def.schedule)}
                />
                <Meta
                  label={t('automationsDraftDestination') as string}
                  value={draftDestination(draft)}
                />
                <Meta
                  label={t('automationsDraftPolicy') as string}
                  value={notifyPolicyLabel(draft.def.delivery?.policy ?? 'always')}
                />
                <Meta
                  label={t('automationsDraftBudget') as string}
                  value={
                    (draft.def.limits?.token_budget ?? 0) > 0
                      ? tf('automationsDraftBudgetValue', {
                          tokens: formatCount(draft.def.limits.token_budget),
                        })
                      : (t('automationsDraftBudgetUnlimited') as string)
                  }
                />
                <Meta
                  label={t('automationsDraftTimeout') as string}
                  value={formatDuration(draft.def.limits?.timeout_ms ?? 0)}
                />
                <Meta label={t('automationsDraftTools') as string} value={draftTools(draft)} />
              </div>

              <Show when={feedback()}>
                {(current) => (
                  <p
                    role={current().kind === 'error' ? 'alert' : 'status'}
                    class={[
                      'm-0 mt-2 text-[0.74rem] leading-snug',
                      current().kind === 'error'
                        ? 'text-[var(--color-danger)]'
                        : 'text-[var(--color-green)]',
                    ].join(' ')}
                  >
                    {current().text}
                  </p>
                )}
              </Show>
            </article>
          );
        }}
      </For>
    </div>
  </section>
);
