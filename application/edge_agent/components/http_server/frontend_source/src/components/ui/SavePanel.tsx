import { Show, type Component, type JSX } from 'solid-js';
import { Button } from './Button';
import { t } from '../../i18n';
import { configSyncError } from '../../state/config';

type SavePanelProps = {
  dirty: boolean;
  saving: boolean;
  loading?: boolean;
  restartRequired?: boolean;
  onSave: () => void;
  onDiscard?: () => void;
  message?: JSX.Element;
  note?: JSX.Element;
  saveLabel?: string;
  disabled?: boolean;
};

export const SavePanel: Component<SavePanelProps> = (props) => {
  const busy = () => props.saving || props.loading;
  return (
    <div class="sticky bottom-0 z-30 flex flex-wrap items-center gap-x-3 gap-y-2 border-t border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)]/95 px-4 py-3 sm:px-5 backdrop-blur">
      <div role="status" class="min-w-0 flex flex-wrap items-center gap-x-3 gap-y-1 text-[0.78rem]">
        <Show when={props.dirty} fallback={
          <Show when={!busy() && !configSyncError()}>
            <span class="text-[var(--color-text-muted)]">{t('savedIndicator')}</span>
          </Show>
        }>
          <span class="text-[var(--color-orange)] font-medium">{t('unsavedIndicator')}</span>
        </Show>
        <Show when={props.restartRequired}>
          <span class="text-[var(--color-orange)]">{t('restartRequiredIndicator')}</span>
        </Show>
      </div>
      {props.message}
      <Show when={props.note}>
        <span class="min-w-0 text-[0.78rem] text-[var(--color-text-muted)]">{props.note}</span>
      </Show>
      <div class="ml-auto flex flex-wrap items-center gap-2">
        <Show when={props.onDiscard}>
          <Button variant="secondary" disabled={props.disabled || busy() || !props.dirty} onClick={props.onDiscard}>
            {t('discardBtn')}
          </Button>
        </Show>
        <Button variant="primary" onClick={props.onSave} disabled={props.disabled || busy() || !props.dirty}>
          {props.saving ? '…' : (props.saveLabel ?? t('saveTabBtn'))}
        </Button>
      </div>
    </div>
  );
};
