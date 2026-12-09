import { createEffect, onCleanup, Show, type JSX, type ParentComponent } from 'solid-js';
import { createUniqueId, useContext } from 'solid-js';
import { RouteActiveContext } from '../../state/dirty';
import { Portal } from 'solid-js/web';

type ModalProps = {
  open: boolean;
  onClose: () => void;
  title?: JSX.Element;
  subtitle?: JSX.Element;
  actions?: JSX.Element;
  widthClass?: string;
};

let openModalCount = 0;
let previousOverflow = '';

export const Modal: ParentComponent<ModalProps> = (props) => {
  let panel: HTMLDivElement | undefined;
  let previousFocus: HTMLElement | null = null;
  const titleId = createUniqueId();
  const active = useContext(RouteActiveContext);
  const visible = () => props.open && active();

  const focusable = () => {
    if (!panel) return [];
    return Array.from(
      panel.querySelectorAll<HTMLElement>(
        'button:not([disabled]), [href], input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex="-1"])',
      ),
    ).filter((element) => element.offsetParent !== null);
  };

  createEffect(() => {
    if (!visible()) return;
    if (openModalCount++ === 0) {
      previousOverflow = document.body.style.overflow;
      document.body.style.overflow = 'hidden';
    }
    previousFocus = document.activeElement as HTMLElement | null;
    queueMicrotask(() => {
      const target =
        panel?.querySelector<HTMLElement>('[autofocus]') ?? focusable()[0] ?? panel;
      target?.focus();
    });
    onCleanup(() => {
      if (--openModalCount === 0) document.body.style.overflow = previousOverflow;
      previousFocus?.focus?.();
      previousFocus = null;
    });
  });

  return (
    <Show when={visible()}>
      <Portal>
        <div
          class="app-modal-backdrop fixed inset-0 z-[1000] flex items-center justify-center p-6 bg-black/60 backdrop-blur-sm"
          onClick={(event) => {
            if (event.target === event.currentTarget) props.onClose();
          }}
          tabindex={-1}
          role="dialog"
          aria-modal="true"
          aria-labelledby={props.title ? titleId : undefined}
          onKeyDown={(event) => {
            if (event.key === 'Escape') {
              event.stopPropagation();
              props.onClose();
              return;
            }
            if (event.key !== 'Tab') return;
            const items = focusable();
            if (!items.length) return;
            const first = items[0]!;
            const last = items[items.length - 1]!;
            if (event.shiftKey && document.activeElement === first) {
              event.preventDefault();
              last.focus();
            } else if (!event.shiftKey && document.activeElement === last) {
              event.preventDefault();
              first.focus();
            }
          }}
        >
          <div
            ref={panel}
            tabindex={-1}
            class={[
              'flex flex-col rounded-[var(--radius-lg)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] shadow-[0_24px_60px_rgba(0,0,0,0.35)] overflow-hidden',
              props.widthClass ?? 'w-full max-w-3xl max-h-[calc(100vh-3rem)]',
            ].join(' ')}
          >
            <Show when={props.title || props.subtitle}>
              <div class="flex items-start justify-between gap-4 p-5 pb-3 flex-wrap">
                <div class="flex flex-col gap-1">
                  <Show when={props.title}>
                    <h2 id={titleId} class="text-base font-bold text-[var(--color-text-primary)] m-0">
                      {props.title}
                    </h2>
                  </Show>
                  <Show when={props.subtitle}>
                    <div class="text-[0.8rem] text-[var(--color-text-muted)]">{props.subtitle}</div>
                  </Show>
                </div>
                <button
                  type="button"
                  onClick={props.onClose}
                  class="text-[var(--color-text-secondary)] hover:text-[var(--color-text-primary)] text-[0.85rem] px-2 py-1 rounded-[var(--radius-sm)] hover:bg-white/5"
                >
                  ✕
                </button>
              </div>
            </Show>
            <div class="flex-1 overflow-auto">{props.children}</div>
            <Show when={props.actions}>
              <div class="flex flex-wrap gap-2 justify-end px-5 py-4 border-t border-[var(--color-border-subtle)]">
                {props.actions}
              </div>
            </Show>
          </div>
        </div>
      </Portal>
    </Show>
  );
};
