import { Copy, CornerDownRight, RotateCcw } from 'lucide-solid';
import { Show, type Component, type JSX } from 'solid-js';

import type { WebImMessage } from '../../api/client';
import { t } from '../../i18n';
import { MarkdownMessage } from './MarkdownMessage';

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
export const ChatMessage: Component<ChatMessageProps> = (props) => {
  const assistant = () => props.message.role !== 'user';
  const time = () => clock(props.message.ts_ms);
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
          text={props.message.text}
          onCopyCode={(code) => {
            props.onCopyCode(code);
          }}
        />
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
