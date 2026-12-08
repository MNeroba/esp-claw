import { createSignal } from 'solid-js';

export type ConfirmOptions = {
  title: string;
  message: string;
  confirmLabel?: string;
  cancelLabel?: string;
  tone?: 'default' | 'danger';
};

type PendingConfirm = ConfirmOptions & {
  resolve: (value: boolean) => void;
};

const [pending, setPending] = createSignal<PendingConfirm | null>(null);

/** Show the shared confirmation dialog. Resolves false when the dialog is
 *  dismissed, replaced by another request, or the caller is unmounted. */
export function requestConfirm(options: ConfirmOptions): Promise<boolean> {
  const current = pending();
  if (current) current.resolve(false);
  return new Promise((resolve) => {
    setPending({ ...options, resolve });
  });
}

export function resolveConfirm(value: boolean) {
  const current = pending();
  if (!current) return;
  setPending(null);
  current.resolve(value);
}

export const confirmDialogState = pending;
