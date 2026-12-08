import { Show, type Component, type JSX } from 'solid-js';

import type { AutomationExecutionState, AutomationItem } from '../../api/client';
import {
  executionStateLabel,
  taskState,
  taskStateLabel,
  type TaskState,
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

export function taskStateTone(state: TaskState): AutomationTone {
  switch (state) {
    case 'running':
      return 'warn';
    case 'error':
      return 'bad';
    case 'completed':
      return 'good';
    case 'paused':
      return 'warn';
    case 'disabled':
    case 'unknown':
      return 'muted';
    case 'scheduled':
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
    case 'delivery_failed':
    case 'interrupted':
      return 'bad';
    case 'cancelled':
    case 'skipped':
    default:
      return 'muted';
  }
}

export const TaskStateBadge: Component<{ item: AutomationItem }> = (props) => {
  const state = () => taskState(props.item);
  return <StatusBadge label={taskStateLabel(state())} tone={taskStateTone(state())} />;
};

export const ExecutionStateBadge: Component<{ state: AutomationExecutionState }> = (props) => (
  <StatusBadge label={executionStateLabel(props.state)} tone={executionStateTone(props.state)} />
);

export const StatCard: Component<{
  label: string;
  value: JSX.Element | string;
  tone?: AutomationTone;
  hint?: JSX.Element | string;
}> = (props) => (
  <div class="min-w-0 rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-surface)] px-3 py-2.5">
    <div class="truncate text-[0.7rem] font-medium leading-tight text-[var(--color-text-secondary)]">
      {props.label}
    </div>
    <div
      class={[
        'mt-0.5 truncate text-[1.02rem] font-semibold leading-tight tabular-nums',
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
      <div class="mt-0.5 truncate text-[0.66rem] leading-tight text-[var(--color-text-secondary)]">
        {props.hint}
      </div>
    </Show>
  </div>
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
