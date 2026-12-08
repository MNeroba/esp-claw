import { ImagePlus, LoaderCircle, SendHorizontal, Square, X } from 'lucide-solid';
import { createEffect, For, Show, type Component } from 'solid-js';

import { t } from '../../i18n';
import { formatBytes } from '../../utils/format';
import { Button } from '../ui/Button';

export type AttachmentMeta = {
  name: string;
  size: number;
  originalSize?: number;
  width?: number;
  height?: number;
  originalWidth?: number;
  originalHeight?: number;
  optimized?: boolean;
};

type ChatComposerProps = {
  draft: string;
  files: string[];
  meta: Record<string, AttachmentMeta>;
  status?: string;
  online: boolean;
  canSend: boolean;
  running: boolean;
  queued: boolean;
  cancelling: boolean;
  uploading: boolean;
  error: string;
  onDraft: (value: string) => void;
  onSend: () => void;
  onStop: () => void;
  onFiles: (files: File[]) => void;
  onRemove: (path: string) => void;
};

const MAX_INPUT_HEIGHT = 200;

/** Message composer with auto-growth, IME-safe Enter handling, image paste and
 *  drag-and-drop, attachment previews and a single Send/Stop control. */
export const ChatComposer: Component<ChatComposerProps> = (props) => {
  let input: HTMLTextAreaElement | undefined;
  let fileInput: HTMLInputElement | undefined;
  let dragDepth = 0;

  const resize = () => {
    if (!input) return;
    input.style.height = 'auto';
    input.style.height = `${Math.min(input.scrollHeight, MAX_INPUT_HEIGHT)}px`;
    input.style.overflowY = input.scrollHeight > MAX_INPUT_HEIGHT ? 'auto' : 'hidden';
  };

  createEffect(() => {
    void props.draft;
    resize();
  });

  const addFiles = (files: FileList | File[] | null | undefined) => {
    const images = Array.from(files ?? []).filter((file) => file.type.startsWith('image/'));
    if (images.length) props.onFiles(images);
  };

  const stop = () => {
    if (!props.cancelling) props.onStop();
  };

  const send = () => {
    if (props.canSend && !props.running && !props.queued && !props.cancelling) props.onSend();
  };

  return (
    <div
      class="relative mx-auto w-full max-w-[824px] px-4 pb-4 sm:px-8"
      onDragEnter={(event) => {
        event.preventDefault();
        dragDepth++;
      }}
      onDragOver={(event) => event.preventDefault()}
      onDragLeave={(event) => {
        event.preventDefault();
        dragDepth = Math.max(0, dragDepth - 1);
      }}
      onDrop={(event) => {
        event.preventDefault();
        dragDepth = 0;
        addFiles(event.dataTransfer?.files);
      }}
    >
      <Show when={props.error}>
        <div role="alert" class="mb-2 rounded-[var(--radius-sm)] bg-[rgba(248,113,113,0.08)] px-3 py-1.5 text-[0.74rem] text-[var(--color-danger)]">
          {props.error}
        </div>
      </Show>

      <div class="rounded-xl border border-[var(--color-border-strong)] bg-white/[0.03] p-3 focus-within:border-[var(--color-accent)]">
        <Show when={props.status}>
          <div class="mb-2 flex items-center gap-2 text-[0.7rem] text-[var(--color-text-muted)]">
            <LoaderCircle class="h-3.5 w-3.5 animate-spin" />
            <span>{props.status}</span>
          </div>
        </Show>
        <Show when={props.files.length > 0}>
          <div class="mb-2 flex flex-wrap gap-2">
            <For each={props.files}>
              {(path) => {
                const info = () => props.meta[path];
                return (
                  <span class="flex min-w-0 max-w-full items-center gap-2 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-black/20 p-1.5 pr-2">
                    <img
                      src={'/files' + path}
                      alt=""
                      class="h-10 w-10 shrink-0 rounded object-cover"
                      loading="lazy"
                    />
                    <span class="min-w-0">
                      <span class="block max-w-[10rem] truncate text-[0.72rem] text-[var(--color-text-secondary)]">
                        {info()?.name ?? path.split('/').pop()}
                      </span>
                      <span class="block text-[0.66rem] tabular-nums text-[var(--color-text-muted)]">
                        {info() && info()!.originalWidth && info()!.width
                          ? `${info()!.originalWidth} × ${info()!.originalHeight} → ${info()!.width} × ${info()!.height}`
                          : ''}
                      </span>
                      <span class="block text-[0.66rem] tabular-nums text-[var(--color-text-muted)]">
                        {info()
                          ? `${formatBytes(info()!.originalSize ?? info()!.size)} → ${formatBytes(info()!.size)}${info()!.optimized ? ` · −${Math.max(0, Math.round((1 - info()!.size / Math.max(1, info()!.originalSize ?? info()!.size)) * 100))}%` : ''}`
                          : ''}
                      </span>
                    </span>
                    <button
                      type="button"
                      class="inline-flex h-6 w-6 shrink-0 items-center justify-center rounded text-[var(--color-text-muted)] hover:bg-white/[0.06] hover:text-[var(--color-text-primary)]"
                      aria-label={t('chatAttachRemove') as string}
                      onClick={() => props.onRemove(path)}
                    >
                      <X class="h-3.5 w-3.5" />
                    </button>
                  </span>
                );
              }}
            </For>
          </div>
        </Show>

        <textarea
          ref={input}
          aria-label={t('webimPlaceholder') as string}
          class="block max-h-[200px] min-h-16 w-full resize-none border-0 bg-transparent text-sm leading-6 outline-none"
          placeholder={t('webimPlaceholder') as string}
          value={props.draft}
          rows={1}
          maxlength={8192}
          onInput={(event) => {
            props.onDraft(event.currentTarget.value);
            resize();
          }}
          onPaste={(event) => {
            const files = Array.from(event.clipboardData?.files ?? []);
            if (files.some((file) => file.type.startsWith('image/'))) {
              event.preventDefault();
              addFiles(files);
            }
          }}
          onKeyDown={(event) => {
            if (event.key === 'Enter' && !event.shiftKey && !event.isComposing) {
              event.preventDefault();
              send();
            }
          }}
        />

        <div class="mt-1 flex items-center justify-between gap-2">
          <input
            ref={fileInput}
            type="file"
            accept="image/*"
            multiple
            class="hidden"
            onChange={(event) => {
              addFiles(event.currentTarget.files);
              event.currentTarget.value = '';
            }}
          />
          <div class="flex items-center gap-2">
            <Button
              variant="ghost"
              size="xs"
              aria-label={t('webimAttach') as string}
              disabled={props.uploading || props.files.length >= 4 || props.running}
              onClick={() => fileInput?.click()}
            >
              <Show when={props.uploading} fallback={<ImagePlus size={18} />}>
                <LoaderCircle size={18} class="animate-spin" />
              </Show>
            </Button>
            <Show when={!props.online}>
              <span class="text-[0.7rem] text-[var(--color-orange)]">{t('webimOffline')}</span>
            </Show>
          </div>

          <Show
            when={props.running || props.cancelling}
            fallback={
              <Show
                when={props.queued}
                fallback={
                  <Button
                    variant="primary"
                    size="sm"
                    aria-label={t('webimSend') as string}
                    disabled={!props.canSend || (!props.draft.trim() && !props.files.length)}
                    onClick={send}
                  >
                    <SendHorizontal size={17} />
                    {t('webimSend')}
                  </Button>
                }
              >
                {/* A queued Core request cannot be removed safely through the
                    current Session Manager API, so no button offers a 409. */}
                <Button variant="secondary" size="sm" disabled aria-label={t('chatProgressQueued') as string}>
                  <LoaderCircle size={14} class="animate-spin" />
                  {t('chatProgressQueued')}
                </Button>
              </Show>
            }
          >
            <Button
              variant="danger-ghost"
              size="sm"
              aria-label={t('chatStop') as string}
              disabled={props.cancelling}
              onClick={stop}
            >
              <Show when={props.cancelling} fallback={<Square size={14} />}>
                <LoaderCircle size={14} class="animate-spin" />
              </Show>
              {props.cancelling ? (t('chatStopping') as string) : (t('chatStop') as string)}
            </Button>
          </Show>
        </div>
      </div>
      <div class="mt-1 flex justify-center text-[0.66rem] text-[var(--color-text-muted)]">
        <span>{props.draft.length > 0 ? `${props.draft.length} / 8192` : ''}</span>
      </div>
    </div>
  );
};
