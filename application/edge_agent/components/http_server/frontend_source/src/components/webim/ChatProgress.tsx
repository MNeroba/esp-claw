import { LoaderCircle, Wrench } from 'lucide-solid';
import { Show, type Component } from 'solid-js';

import type { WebImPhase, WebImProgress } from '../../api/client';
import { t, tf, type TKey } from '../../i18n';
import { formatDuration } from '../../utils/format';

const PHASE_KEYS: Record<WebImPhase, TKey> = {
  idle: 'chatProgressWorking',
  preparing_context: 'chatProgressPreparing',
  waiting_llm: 'chatProgressWaiting',
  executing_tool: 'chatProgressTool',
  processing_result: 'chatProgressProcessing',
  generating_response: 'chatProgressGenerating',
};

type ChatProgressProps = {
  queued: boolean;
  running: boolean;
  cancelling: boolean;
  progress: WebImProgress | null;
  elapsedMs: number;
  model: string;
};

/** Real request lifecycle from Agent Core diagnostics. No fabricated progress
 *  percentage and no private reasoning text. */
export const ChatProgress: Component<ChatProgressProps> = (props) => {
  const phaseLabel = () => {
    if (props.cancelling) return t('chatStopping') as string;
    if (props.queued) return t('chatProgressQueued') as string;
    return t(PHASE_KEYS[props.progress?.phase ?? 'idle']) as string;
  };
  const active = () => props.queued || props.running || props.cancelling;

  return (
    <Show when={active()}>
      <div
        class="chat-flow flex flex-wrap items-center gap-x-3 gap-y-1 border-t border-[var(--color-border-subtle)] px-4 py-2 text-[0.72rem] text-[var(--color-text-muted)] sm:px-8"
        role="status"
        aria-live="polite"
      >
        <span class="inline-flex items-center gap-1.5 font-medium text-[var(--color-text-secondary)]">
          <LoaderCircle class="h-3.5 w-3.5 animate-spin text-[var(--color-accent-soft)]" />
          {phaseLabel()}
        </span>
        <Show when={props.running && props.progress?.tool && !props.cancelling}>
          <span class="inline-flex items-center gap-1 rounded-full border border-[var(--color-border-subtle)] bg-white/[0.03] px-2 py-0.5 font-mono text-[0.68rem] text-[var(--color-text-secondary)]">
            <Wrench class="h-3 w-3" />
            {props.progress!.tool}
          </span>
        </Show>
        <Show when={props.elapsedMs > 0}>
          <span class="tabular-nums">
            {tf('chatProgressElapsed', { duration: formatDuration(props.elapsedMs) })}
          </span>
        </Show>
        <Show when={props.model}>
          <span class="truncate font-mono text-[0.68rem]" title={props.model}>
            {props.model}
          </span>
        </Show>
        <Show when={props.running && (props.progress?.iterations ?? 0) > 0}>
          <span class="tabular-nums">
            {tf('chatProgressIterations', { count: props.progress!.iterations })}
          </span>
        </Show>
        <Show when={props.running && (props.progress?.tool_calls ?? 0) > 0}>
          <span class="tabular-nums">
            {tf('chatProgressToolCalls', { count: props.progress!.tool_calls })}
          </span>
        </Show>
      </div>
    </Show>
  );
};
