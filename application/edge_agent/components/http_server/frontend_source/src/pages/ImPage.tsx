import { createSignal, Show, type Component } from 'solid-js';

import type { AppConfig } from '../api/client';
import { Banner } from '../components/ui/Banner';
import { TextInput } from '../components/ui/FormField';
import { Switch } from '../components/ui/Switch';
import { PageHeader } from '../components/ui/PageHeader';
import { SavePanel } from '../components/ui/SavePanel';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { TabShell } from '../components/layout/TabShell';
import { t } from '../i18n';
import { createConfigTab } from '../state/configTab';
import { pushToast } from '../state/toast';

type ImForm = {
  tg_bot_token: string;
  tg_admin_user_id: string;
  tg_send_reasoning: boolean;
};

function isValidTelegramAdminUserId(value: string): boolean {
  return /^[1-9]\d{0,19}$/.test(value);
}

export const ImPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const tab = createConfigTab<ImForm>({
    tab: 'im',
    groups: ['im'],
    toForm: (config: Partial<AppConfig>) => ({
      tg_bot_token: config.tg_bot_token ?? '',
      tg_admin_user_id: config.tg_admin_user_id ?? '',
      tg_send_reasoning: config.tg_send_reasoning === 'true',
    }),
    fromForm: (form) => ({
      tg_bot_token: form.tg_bot_token.trim(),
      tg_admin_user_id: form.tg_admin_user_id.trim(),
      tg_send_reasoning: form.tg_send_reasoning ? 'true' : 'false',
    }),
  });
  const [validationError, setValidationError] = createSignal<string | null>(null);
  const [confirmOpen, setConfirmOpen] = createSignal(false);

  const isConfigured = () =>
    !!tab.form.tg_bot_token.trim() && isValidTelegramAdminUserId(tab.form.tg_admin_user_id.trim());

  const handleSave = async () => {
    const token = tab.form.tg_bot_token.trim();
    const adminId = tab.form.tg_admin_user_id.trim();
    const message = token && !adminId
      ? (t('tgAdminUserIdRequired') as string)
      : adminId && !token
        ? (t('tgBotTokenRequired') as string)
        : adminId && !isValidTelegramAdminUserId(adminId)
          ? (t('tgAdminUserIdInvalid') as string)
          : null;

    if (message) {
      setValidationError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    setValidationError(null);
    await tab.save();
    setConfirmOpen(true);
  };

  return (
    <TabShell>
      <PageHeader title={t('navIm') as string} description={t('sectionIm') as string} />

      <Show when={validationError() ?? tab.error()}>
        <div class="px-5 pt-4">
          <Banner kind="error" message={validationError() ?? tab.error() ?? undefined} />
        </div>
      </Show>

      <section class="px-5 py-5">
        <div class="mb-4 flex items-center justify-between border-b border-[var(--color-border-subtle)] pb-3">
          <h2 class="m-0 text-[0.95rem] font-semibold text-[var(--color-text-primary)]">Telegram</h2>
          <span class={isConfigured() ? 'text-xs text-emerald-400' : 'text-xs text-[var(--color-text-muted)]'}>
            {isConfigured() ? (t('imConfigured') as string) : (t('imNotConfigured') as string)}
          </span>
        </div>

        <div class="grid gap-4 sm:grid-cols-2">
          <TextInput
            full
            type="password"
            label={t('tgBotToken')}
            value={tab.form.tg_bot_token}
            onInput={(event) => tab.setForm('tg_bot_token', event.currentTarget.value)}
          />
          <TextInput
            full
            type="text"
            label={t('tgAdminUserId')}
            placeholder="123456789"
            value={tab.form.tg_admin_user_id}
            onInput={(event) => tab.setForm('tg_admin_user_id', event.currentTarget.value)}
          />
        </div>
        <p class="mt-3 max-w-2xl text-xs leading-relaxed text-[var(--color-text-muted)]">
          {t('tgAdminUserIdHint')}
        </p>
        <div class="mt-5 border-t border-[var(--color-border-subtle)] pt-4">
          <Switch
            checked={tab.form.tg_send_reasoning}
            onChange={(checked) => tab.setForm('tg_send_reasoning', checked)}
            label={t('tgSendReasoning') as string}
            hint={t('tgSendReasoningHint') as string}
          />
        </div>
      </section>

      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        onSave={() => handleSave().catch((error: unknown) => {
          const message = error instanceof Error ? error.message : String(error);
          setValidationError(message);
        })}
        onDiscard={tab.discard}
        note={t('restartHint') as string}
      />
      <RestartConfirmModal
        open={confirmOpen()}
        onClose={() => setConfirmOpen(false)}
        onConfirm={() => {
          setConfirmOpen(false);
          props.onRestartRequest();
        }}
        subtitle={t('restartHint') as string}
      />
    </TabShell>
  );
};
