import { createSignal, Show, type Component } from 'solid-js';

import type { AppConfig, TelegramLanguage } from '../api/client';
import { Banner } from '../components/ui/Banner';
import { SelectInput, TextInput } from '../components/ui/FormField';
import { Switch } from '../components/ui/Switch';
import { PageHeader } from '../components/ui/PageHeader';
import { SavePanel } from '../components/ui/SavePanel';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { TabShell } from '../components/layout/TabShell';
import { TelegramCommandMenu } from '../components/im/TelegramCommandMenu';
import { t } from '../i18n';
import { createConfigTab } from '../state/configTab';
import { pushToast } from '../state/toast';

type ImForm = {
  tg_bot_token: string;
  tg_admin_user_id: string;
  tg_send_reasoning: boolean;
  tg_language: TelegramLanguage;
  tg_live_progress: boolean;
  tg_notifications: boolean;
  tg_quick_actions: boolean;
  tg_auto_register: boolean;
  session_retention_days: string;
};

function isValidTelegramAdminUserId(value: string): boolean {
  return /^[1-9]\d{0,19}$/.test(value);
}

/** `auto` is the firmware default, so unknown and absent values fall back to it. */
function telegramLanguage(value: string | undefined): TelegramLanguage {
  return value === 'ru' || value === 'en' ? value : 'auto';
}

/** Boolean settings are stored as "true"/"false" strings. An absent value means
 *  the firmware default, which is enabled for all three switches. */
function telegramFlag(value: string | undefined, fallback: boolean): boolean {
  if (value === 'true') return true;
  if (value === 'false') return false;
  return fallback;
}

export const ImPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const tab = createConfigTab<ImForm>({
    tab: 'im',
    groups: ['im'],
    toForm: (config: Partial<AppConfig>) => ({
      tg_bot_token: config.tg_bot_token ?? '',
      tg_admin_user_id: config.tg_admin_user_id ?? '',
      tg_send_reasoning: config.tg_send_reasoning === 'true',
      tg_language: telegramLanguage(config.tg_language),
      tg_live_progress: telegramFlag(config.tg_live_progress, true),
      tg_notifications: telegramFlag(config.tg_notifications, true),
      tg_quick_actions: telegramFlag(config.tg_quick_actions, false),
      tg_auto_register: telegramFlag(config.tg_auto_register, true),
      session_retention_days: config.session_retention_days || '0',
    }),
    fromForm: (form) => ({
      tg_bot_token: form.tg_bot_token.trim(),
      tg_admin_user_id: form.tg_admin_user_id.trim(),
      tg_send_reasoning: form.tg_send_reasoning ? 'true' : 'false',
      tg_language: form.tg_language,
      tg_live_progress: form.tg_live_progress ? 'true' : 'false',
      tg_notifications: form.tg_notifications ? 'true' : 'false',
      tg_quick_actions: form.tg_quick_actions ? 'true' : 'false',
      tg_auto_register: form.tg_auto_register ? 'true' : 'false',
      session_retention_days: form.session_retention_days,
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

      <section class="border-t border-[var(--color-border-subtle)] px-5 py-5">
        <div class="mb-4 border-b border-[var(--color-border-subtle)] pb-3">
          <h2 class="m-0 text-[0.95rem] font-semibold text-[var(--color-text-primary)]">
            {t('tgInterfaceTitle')}
          </h2>
          <p class="m-0 mt-1 max-w-2xl text-xs leading-relaxed text-[var(--color-text-muted)]">
            {t('tgInterfaceHint')}
          </p>
        </div>

        <div class="max-w-md">
          <SelectInput
            label={t('tgLanguage') as string}
            hint={t('tgLanguageHint') as string}
            value={tab.form.tg_language}
            onChange={(event) =>
              tab.setForm('tg_language', telegramLanguage(event.currentTarget.value))
            }
          >
            <option value="auto">{t('tgLanguageAuto')}</option>
            <option value="ru">{t('tgLanguageRu')}</option>
            <option value="en">{t('tgLanguageEn')}</option>
          </SelectInput>
        </div>

        <div class="mt-5 grid gap-x-6 gap-y-4 sm:grid-cols-2">
          <Switch
            checked={tab.form.tg_live_progress}
            onChange={(checked) => tab.setForm('tg_live_progress', checked)}
            label={t('tgLiveProgress') as string}
            hint={t('tgLiveProgressHint') as string}
          />
          <Switch
            checked={tab.form.tg_notifications}
            onChange={(checked) => tab.setForm('tg_notifications', checked)}
            label={t('tgNotifications') as string}
            hint={t('tgNotificationsHint') as string}
          />
          <Switch
            checked={tab.form.tg_quick_actions}
            onChange={(checked) => tab.setForm('tg_quick_actions', checked)}
            label={t('tgQuickActions') as string}
            hint={t('tgQuickActionsHint') as string}
          />
          <Switch
            checked={tab.form.tg_auto_register}
            onChange={(checked) => tab.setForm('tg_auto_register', checked)}
            label={t('tgAutoRegister') as string}
            hint={t('tgAutoRegisterHint') as string}
          />
          <SelectInput
            label={t('sessionRetention') as string}
            value={tab.form.session_retention_days}
            onChange={(event) => tab.setForm('session_retention_days', event.currentTarget.value)}
          >
            <option value="0">{t('sessionRetentionNever') as string}</option>
            <option value="7">7 {t('sessionRetentionDays') as string}</option>
            <option value="14">14 {t('sessionRetentionDays') as string}</option>
            <option value="30">30 {t('sessionRetentionDays') as string}</option>
            <option value="90">90 {t('sessionRetentionDays') as string}</option>
          </SelectInput>
        </div>

        <div class="mt-5 border-t border-[var(--color-border-subtle)] pt-4">
          <div class="flex flex-wrap items-center gap-2">
            <Switch checked={false} disabled label={t('tgStreaming') as string} />
            <span class="inline-flex items-center rounded-full border border-[var(--color-border-subtle)] bg-white/[0.03] px-2 py-0.5 text-[0.7rem] text-[var(--color-text-muted)]">
              {t('tgStreamingUnavailable')}
            </span>
          </div>
          <p class="m-0 mt-2 max-w-2xl text-xs leading-relaxed text-[var(--color-text-muted)]">
            {t('tgStreamingNote')}
          </p>
        </div>
      </section>

      <TelegramCommandMenu />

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
