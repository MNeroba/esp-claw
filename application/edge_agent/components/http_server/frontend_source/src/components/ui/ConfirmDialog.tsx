import { Show, type Component } from 'solid-js';

import { t } from '../../i18n';
import { Button } from './Button';
import { Modal } from './Modal';
import { confirmDialogState, resolveConfirm } from '../../state/confirm';

/** Single host rendered once by App; any page can await requestConfirm(). */
export const ConfirmDialogHost: Component = () => {
  const pending = confirmDialogState;
  return (
    <Show when={pending()}>
      {(options) => (
        <Modal
          open
          onClose={() => resolveConfirm(false)}
          title={options().title}
          widthClass="w-full max-w-md"
          actions={
            <>
              <Button variant="secondary" onClick={() => resolveConfirm(false)}>
                {options().cancelLabel ?? (t('automationsCancel') as string)}
              </Button>
              <Button
                variant={options().tone === 'danger' ? 'danger-ghost' : 'primary'}
                onClick={() => resolveConfirm(true)}
                autofocus
              >
                {options().confirmLabel ?? (t('automationsSave') as string)}
              </Button>
            </>
          }
        >
          <p class="m-0 px-5 pb-4 text-[0.86rem] leading-6 text-[var(--color-text-secondary)]">
            {options().message}
          </p>
        </Modal>
      )}
    </Show>
  );
};
