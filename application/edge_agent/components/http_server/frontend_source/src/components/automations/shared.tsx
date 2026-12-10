import { Show, type Component, type JSX } from 'solid-js';

import type {
  AutomationExecutionState,
  AutomationItem,
  AutomationWorkerRuntime,
} from '../../api/client';
import { t } from '../../i18n';
import {
  definitionState,
  definitionStateLabel,
  deliveryStateLabel,
  executionStateLabel,
  executionStateShortLabel,
  isCompletedOnce,
  taskExecution,
  taskExecutionStateLabel,
  type DefinitionState,
} from '../../utils/automations';

export type AutomationTone = 'neutral' | 'good' | 'warn' | 'bad' | 'muted';

const BADGE_CLASSES: Record<AutomationTone, string> = {
  neutral: 'border-[var(--color-border-subtle)] bg-white/[0.03] text-[var(--color-text-secondary)]',
  good: 'border-[rgba(104,211,145,0.22)] bg-[var(--color-green-dim)] text-[var(--color-green)]',
  warn: 'border-[rgba(246,173,85,0.25)] bg-[rgba(246,173,85,0.08)] text-[var(--color-orange)]',
  bad: 'border-[rgba(248,113,113,0.28)] bg-[rgba(248,113,113,0.08)] text-[var(--color-danger)]',
  muted: 'border-[var(--color-border-subtle)] bg-white/[0.02] text-[var(--color-text-muted)]',
};

export const StatusBadge: Component<{
  label: string;
  tone?: AutomationTone;
  class?: string;
}> = (props) => (
  <span
    class={[
      'inline-flex max-w-full items-center gap-1.5 truncate rounded-full border px-2 py-0.5 text-[0.7rem] font-medium leading-5',
      BADGE_CLASSES[props.tone ?? 'neutral'],
      props.class ?? '',
    ]
      .filter(Boolean)
      .join(' ')}
  >
    <span
      class={[
        'h-1.5 w-1.5 shrink-0 rounded-full',
        props.tone === 'good'
          ? 'bg-[var(--color-green)]'
          : props.tone === 'warn'
            ? 'bg-[var(--color-orange)]'
            : props.tone === 'bad'
              ? 'bg-[var(--color-danger)]'
              : props.tone === 'muted'
                ? 'bg-[var(--color-text-muted)]'
                : 'bg-[var(--color-text-secondary)]',
      ].join(' ')}
      aria-hidden="true"
    />
    <span class="truncate">{props.label}</span>
  </span>
);

export function definitionStateTone(state: DefinitionState): AutomationTone {
  switch (state) {
    case 'paused':
      return 'warn';
    case 'disabled':
      return 'muted';
    case 'enabled':
    default:
      return 'neutral';
  }
}

export function executionStateTone(state: AutomationExecutionState): AutomationTone {
  switch (state) {
    case 'success':
    case 'no_changes':
      return 'good';
    case 'running':
    case 'queued':
      return 'warn';
    case 'failed':
    case 'timeout':
    case 'interrupted':
      return 'bad';
    case 'delivery_failed':
      // Legacy records only: delivery failure is a warning, not a failed run.
      return 'warn';
    case 'cancelled':
    case 'skipped':
    default:
      return 'muted';
  }
}

/** Delivery is a separate axis from execution state and never marks a run as
 *  failed. Terminal misses and in-flight sends deliberately use the warning
 *  tone. */
export function deliveryStateTone(state: string): AutomationTone {
  switch (state) {
    case 'delivered':
      return 'good';
    case 'stored':
      return 'neutral';
    case 'pending':
    case 'sending':
    case 'failed':
    case 'not_sent':
    case 'unknown':
    case 'unavailable':
      return 'warn';
    case 'skipped':
      return 'muted';
    default:
      return 'muted';
  }
}

export const TaskStateBadge: Component<{ item: AutomationItem }> = (props) => {
  const state = () => definitionState(props.item);
  return (
    <span class="inline-flex min-w-0 flex-wrap items-center gap-1">
      <StatusBadge label={definitionStateLabel(state())} tone={definitionStateTone(state())} />
      <Show when={isCompletedOnce(props.item)}>
        <StatusBadge label={t('automationsStatusCompleted') as string} tone="muted" />
      </Show>
    </span>
  );
};

/** Execution is a separate axis: the task often stays Enabled while its last
 *  run succeeded, failed, or was never started. */
export const TaskExecutionBadge: Component<{
  item: AutomationItem;
  runtime?: AutomationWorkerRuntime | null;
}> = (props) => {
  const view = () => taskExecution(props.item, props.runtime);
  const tone = (): AutomationTone => {
    const state = view().state;
    return state === 'scheduled' ? 'muted' : executionStateTone(state);
  };
  return (
    <span class="inline-flex min-w-0 flex-wrap items-center gap-1">
      <StatusBadge label={taskExecutionStateLabel(view().state)} tone={tone()} />
      <Show when={props.item.last_execution?.state === 'running' && view().state !== 'running'}>
        <StatusBadge label={executionStateShortLabel('interrupted')} tone="bad" />
      </Show>
    </span>
  );
};

export const ExecutionStateBadge: Component<{
  state: AutomationExecutionState;
  short?: boolean;
}> = (props) => (
  <StatusBadge
    label={
      props.short
        ? executionStateShortLabel(props.state)
        : executionStateLabel(props.state)
    }
    tone={executionStateTone(props.state)}
  />
);

/** Separate delivery badge shown next to the execution state. */
export const DeliveryBadge: Component<{ state: string; class?: string }> = (props) => (
  <Show when={props.state}>
    <StatusBadge
      label={deliveryStateLabel(props.state)}
      tone={deliveryStateTone(props.state)}
      class={props.class}
    />
  </Show>
);

/** `notified` means a successful delivery only: render the badge just when it
 *  is true instead of showing a negative "not notified" state. */
export const NotifiedBadge: Component<{ notified: boolean }> = (props) => (
  <Show when={props.notified}>
    <StatusBadge label={t('automationsHistoryFieldNotified') as string} tone="good" />
  </Show>
);

export const StatCard: Component<{
  label: string;
  value: JSX.Element | string;
  tone?: AutomationTone;
  hint?: JSX.Element | string;
  onClick?: () => void;
  active?: boolean;
  title?: string;
}> = (props) => (
  <button
    type="button"
    class={[
      'min-w-0 rounded-xl border bg-[var(--color-surface)] px-3 py-2.5 text-left transition',
      props.onClick
        ? 'cursor-pointer hover:border-[var(--color-border-strong)] hover:bg-[var(--color-bg-card-hover)]'
        : 'cursor-default',
      props.active
        ? 'border-[var(--color-accent-soft)]/70 bg-[var(--color-accent-dim)]'
        : 'border-[var(--color-border-subtle)]',
    ].join(' ')}
    disabled={!props.onClick}
    aria-pressed={props.onClick ? props.active : undefined}
    title={props.title}
    onClick={() => props.onClick?.()}
  >
    <div class="text-[0.7rem] font-medium leading-snug text-[var(--color-text-secondary)]">
      {props.label}
    </div>
    <div
      class={[
        'mt-0.5 text-[0.98rem] font-semibold leading-snug tabular-nums',
        props.tone === 'good'
          ? 'text-[var(--color-green)]'
          : props.tone === 'warn'
            ? 'text-[var(--color-orange)]'
            : props.tone === 'bad'
              ? 'text-[var(--color-danger)]'
              : props.tone === 'muted'
                ? 'text-[var(--color-text-muted)]'
                : 'text-[var(--color-text-primary)]',
      ].join(' ')}
      title={typeof props.value === 'string' ? props.value : undefined}
    >
      {props.value}
    </div>
    <Show when={props.hint}>
      <div class="mt-0.5 text-[0.66rem] leading-snug text-[var(--color-text-secondary)]">
        {props.hint}
      </div>
    </Show>
  </button>
);

export const EmptyState: Component<{ children: JSX.Element }> = (props) => (
  <div class="rounded-[var(--radius-md)] border border-dashed border-[var(--color-border-subtle)] px-4 py-10 text-center text-[0.85rem] text-[var(--color-text-muted)]">
    {props.children}
  </div>
);

export const InlineMeta: Component<{ children: JSX.Element; class?: string }> = (props) => (
  <span
    class={[
      'block truncate text-[0.72rem] leading-snug text-[var(--color-text-muted)]',
      props.class ?? '',
    ]
      .filter(Boolean)
      .join(' ')}
  >
    {props.children}
  </span>
);
