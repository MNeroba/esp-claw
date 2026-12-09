import { Copy, CornerDownRight, RotateCcw } from 'lucide-solid';
import { For, Show, createSignal, type Component, type JSX } from 'solid-js';

import type { WebImMessage } from '../../api/client';
import { t, type TKey } from '../../i18n';
import { MarkdownMessage } from './MarkdownMessage';
import { splitWebimAttachments, webimAttachmentUrl } from '../../utils/webimAttachments';

export type SystemNoteKind = 'cancelled' | 'timeout' | 'error';

export type SystemNote = {
  kind: SystemNoteKind;
  reason: string;
  technical: string;
};

const SYSTEM_PREFIX =
  'Session note: the previous request failed before producing a final answer.';

const KNOWN_REASONS: Array<[RegExp, TKey]> = [
  [/cancel/i, 'chatSystemReasonCancelled'],
  [/tim(e|ed)\s*out|timeout/i, 'chatSystemReasonTimeout'],
  [/token budget|context budget|exceeds remaining/i, 'chatSystemReasonBudget'],
  [/agent unavailable|agent core/i, 'chatSystemReasonAgent'],
];

/** Core persists a plain assistant record for a failed/cancelled run. It must
 *  not be rendered like a model answer, and common reasons are localized. */
export function parseSystemNote(text: string): SystemNote | null {
  const normalized = (text ?? '').trim();
  if (!normalized.startsWith(SYSTEM_PREFIX)) return null;
  const rest = normalized.slice(SYSTEM_PREFIX.length).trim();
  const lines = rest.split('\n');
  const reasonLine = lines.find((line) => line.toLowerCase().startsWith('reason:'));
  const reason = reasonLine ? reasonLine.replace(/^reason:\s*/i, '').trim() : '';
  const technical = lines
    .filter((line) => line !== reasonLine)
    .join('\n')
    .trim();
  const kind: SystemNoteKind = /cancel/i.test(reason)
    ? 'cancelled'
    : /tim(e|ed)\s*out|timeout/i.test(reason)
      ? 'timeout'
      : 'error';
  return { kind, reason, technical };
}

const NOTE_TITLES: Record<SystemNoteKind, TKey> = {
  cancelled: 'chatSystemCancelled',
  timeout: 'chatSystemTimeout',
  error: 'chatSystemError',
};

function localizedReason(note: SystemNote): string {
  for (const [pattern, key] of KNOWN_REASONS) {
    if (pattern.test(note.reason)) return t(key) as string;
  }
  return note.reason || (t('chatSystemReasonUnknown') as string);
}

function noteClock(ms: number | undefined): string {
  if (!ms || !Number.isFinite(ms)) return '';
  try {
    return new Intl.DateTimeFormat(undefined, { timeStyle: 'short' }).format(new Date(ms));
  } catch {
    return '';
  }
}

export const SystemNotice: Component<{ note: SystemNote; timestamp?: number }> = (props) => (
  <div
    class={[
      'rounded-lg border px-3 py-2 text-[0.78rem] leading-relaxed',
      props.note.kind === 'cancelled'
        ? 'border-[var(--color-border-subtle)] bg-white/[0.02] text-[var(--color-text-secondary)]'
        : 'border-[rgba(246,173,85,0.25)] bg-[rgba(246,173,85,0.06)] text-[var(--color-orange)]',
    ].join(' ')}
    role={props.note.kind === 'cancelled' ? 'status' : 'alert'}
  >
    <div class="flex flex-wrap items-center gap-2">
      <span class="font-medium">{t(NOTE_TITLES[props.note.kind]) as string}</span>
      <Show when={noteClock(props.timestamp)}>
        <span class="text-[0.66rem] tabular-nums opacity-80">{noteClock(props.timestamp)}</span>
      </Show>
    </div>
    <p class="m-0 mt-1 text-[var(--color-text-primary)]">{localizedReason(props.note)}</p>
    <Show when={props.note.technical}>
      <details class="mt-1 text-[0.7rem] text-[var(--color-text-muted)]">
        <summary class="cursor-pointer">{t('chatSystemDetails') as string}</summary>
        <pre class="m-0 mt-1 max-h-32 overflow-auto whitespace-pre-wrap break-words font-mono">
          {props.note.technical}
        </pre>
      </details>
    </Show>
  </div>
);

type ChatMessageProps = {
  message: WebImMessage;
  isLastAssistant: boolean;
  busy: boolean;
  onCopy: (text: string) => void;
  onCopyCode: (code: string) => void;
  onRetry: (message: WebImMessage) => void;
  onContinue: () => void;
};

function clock(ms: number | undefined): string {
  if (!ms || !Number.isFinite(ms)) return '';
  try {
    return new Intl.DateTimeFormat(undefined, { timeStyle: 'short' }).format(new Date(ms));
  } catch {
    return '';
  }
}

const IconButton: Component<{
  label: string;
  disabled?: boolean;
  onClick: () => void;
  children: JSX.Element;
}> = (props) => (
  <button
    type="button"
    class="inline-flex h-6 w-6 items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-text-secondary)] transition hover:bg-white/[0.06] hover:text-[var(--color-text-primary)] disabled:opacity-40"
    aria-label={props.label}
    title={props.label}
    disabled={props.disabled}
    onClick={props.onClick}
  >
    {props.children}
  </button>
);

/** One chat message with a compact action toolbar. Assistant output keeps the
 *  existing DOMPurify + Markdown pipeline and never renders raw reasoning. */
const HistoryImage: Component<{ path: string }> = (props) => {
  const [unavailable, setUnavailable] = createSignal(false);
  const name = () => props.path.split('/').pop() || 'image';
  return (
    <Show when={!unavailable()} fallback={
      <div class="my-1 rounded-lg border border-white/10 px-3 py-2 text-xs text-[var(--color-text-secondary)]">
        {t('chatImageUnavailable')}
      </div>
    }>
      <a href={webimAttachmentUrl(props.path)} target="_blank" rel="noopener noreferrer"
        class="my-1 block max-w-xs overflow-hidden rounded-lg" title={name()}>
        <img src={webimAttachmentUrl(props.path)} alt={name()} loading="lazy"
          class="max-h-60 max-w-full rounded-lg object-contain"
          onError={() => setUnavailable(true)} />
      </a>
    </Show>
  );
};

export const ChatMessage: Component<ChatMessageProps> = (props) => {
  const assistant = () => props.message.role !== 'user';
  const time = () => clock(props.message.ts_ms);
  const attachment = () => assistant() ? { text: props.message.text, files: [] as string[] } : splitWebimAttachments(props.message.text);
  return (
    <article
      class={[
        'group min-w-0',
        assistant() ? 'w-full self-start' : 'max-w-[88%] self-end rounded-2xl bg-white/[0.055] px-4 py-2.5',
      ].join(' ')}
      data-role={props.message.role}
    >
      <div
        class={[
          'mb-1 flex items-center gap-2 text-[0.66rem] font-medium text-[var(--color-text-muted)]',
          assistant() ? '' : 'justify-end',
        ].join(' ')}
      >
        <span>{assistant() ? (t('chatAssistant') as string) : (t('chatYou') as string)}</span>
        <Show when={time()}>
          <span class="tabular-nums">{time()}</span>
        </Show>
      </div>
      <div
        class={[
          'min-w-0 text-[0.9rem] leading-7',
          assistant() ? 'text-[var(--color-text-primary)]' : 'text-[var(--color-text-primary)]',
        ].join(' ')}
      >
        <MarkdownMessage
          preview={assistant()}
          text={attachment().text}
          onCopyCode={(code) => {
            props.onCopyCode(code);
          }}
        />
        <For each={attachment().files}>{(path) => <HistoryImage path={path} />}</For>
      </div>
      <div
        class={[
          'mt-1 flex h-6 items-center gap-0.5 transition',
          assistant()
            ? 'opacity-100'
            : 'justify-end opacity-100',
        ].join(' ')}
      >
        <IconButton label={t('chatCopy') as string} onClick={() => props.onCopy(props.message.text)}>
          <Copy class="h-3.5 w-3.5" />
        </IconButton>
        <Show when={assistant()}>
          <IconButton
            label={t('chatRetryAction') as string}
            disabled={props.busy}
            onClick={() => props.onRetry(props.message)}
          >
            <RotateCcw class="h-3.5 w-3.5" />
          </IconButton>
          <Show when={props.isLastAssistant}>
            <IconButton
              label={t('chatContinue') as string}
              disabled={props.busy}
              onClick={props.onContinue}
            >
              <CornerDownRight class="h-3.5 w-3.5" />
            </IconButton>
          </Show>
        </Show>
      </div>
    </article>
  );
};
