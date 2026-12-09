import { createSignal, Show, type Component } from 'solid-js';

import type { AppConfig, TelegramLanguage } from '../api/client';
import { StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { Banner } from '../components/ui/Banner';
import { SelectInput, TextInput } from '../components/ui/FormField';
import { Switch } from '../components/ui/Switch';
import { PageHeader } from '../components/ui/PageHeader';
import { SavePanel } from '../components/ui/SavePanel';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { TabShell } from '../components/layout/TabShell';
import { TelegramCommandMenu } from '../components/im/TelegramCommandMenu';
import { t } from '../i18n';
import { appConfig } from '../state/config';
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
};

function isValidTelegramAdminUserId(value: string): boolean {
  return /^[1-9]\d{0,19}$/.test(value);
}

/** `auto` is the firmware default, so unknown and absent values fall back to it. */
function telegramLanguage(value: string | undefined): TelegramLanguage {
  return value === 'ru' || value === 'en' ? value : 'auto';
}

/** Older firmware may omit a field. In that case show its firmware default. */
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
    }),
  });
  const [showValidation, setShowValidation] = createSignal(false);
  const [confirmOpen, setConfirmOpen] = createSignal(false);

  const isConfigured = () =>
    !!appConfig().tg_bot_token && isValidTelegramAdminUserId(appConfig().tg_admin_user_id ?? '');

  const validationError = () => {
    if (!showValidation()) return null;
    const token = tab.form.tg_bot_token.trim();
    const adminId = tab.form.tg_admin_user_id.trim();
    if (token && !adminId) return t('tgAdminUserIdRequired');
    if (adminId && !token) return t('tgBotTokenRequired');
    if (adminId && !isValidTelegramAdminUserId(adminId)) return t('tgAdminUserIdInvalid');
    return null;
  };

  const handleSave = async () => {
    setShowValidation(true);
    const message = validationError();
    if (message) {
      pushToast(message, 'error', 5000);
      return;
    }
    setShowValidation(false);
    if (await tab.save() && tab.restartRequired()) setConfirmOpen(true);
  };

  return (
    <TabShell>
      <PageHeader title={t('navIm') as string} />

      <Show when={validationError() ?? tab.error()}>
        <div class="px-5 pt-4">
          <Banner kind="error" message={validationError() ?? tab.error() ?? undefined} />
        </div>
      </Show>

      <div class="divide-y divide-[var(--color-border-subtle)]">
        <StaticConfigBlock title={t('tgConnectionTitle')}>
          <div class="grid gap-4 pt-3 sm:grid-cols-2">
            <TextInput
              type="password"
              label={t('tgBotToken')}
              value={tab.form.tg_bot_token}
              onInput={(event) => tab.setForm('tg_bot_token', event.currentTarget.value)}
            />
            <TextInput
              inputmode="numeric"
              label={t('tgAdminUserId')}
              hint={t('tgAdminUserIdHint')}
              value={tab.form.tg_admin_user_id}
              onInput={(event) => tab.setForm('tg_admin_user_id', event.currentTarget.value)}
            />
          </div>
          <Show when={!tab.loading()}>
            <p class="mb-0 mt-3 text-xs text-[var(--color-text-muted)]">
              {isConfigured() ? t('imConfigured') : t('imNotConfigured')}
            </p>
          </Show>
        </StaticConfigBlock>
        <StaticConfigBlock title={t('tgInterfaceTitle')}>
          <div class="grid gap-4 pt-3 sm:grid-cols-2">
            <SelectInput
              label={t('tgLanguage')}
              hint={t('tgLanguageHint')}
              value={tab.form.tg_language}
              onChange={(event) => tab.setForm('tg_language', telegramLanguage(event.currentTarget.value))}
            >
              <option value="auto">{t('tgLanguageAuto')}</option>
              <option value="ru">{t('tgLanguageRu')}</option>
              <option value="en">{t('tgLanguageEn')}</option>
            </SelectInput>
            <Switch
              checked={tab.form.tg_quick_actions}
              onChange={(checked) => tab.setForm('tg_quick_actions', checked)}
              label={t('tgQuickActions')}
              hint={t('tgQuickActionsHint')}
            />
            <Switch
              checked={tab.form.tg_send_reasoning}
              onChange={(checked) => tab.setForm('tg_send_reasoning', checked)}
              label={t('tgSendReasoning')}
              hint={t('tgSendReasoningHint')}
            />
            <Switch
              checked={tab.form.tg_live_progress}
              onChange={(checked) => tab.setForm('tg_live_progress', checked)}
              label={t('tgLiveProgress')}
              hint={t('tgLiveProgressHint')}
            />
          </div>
        </StaticConfigBlock>
        <StaticConfigBlock title={t('tgNotifications')}>
          <Switch
            class="pt-3"
            checked={tab.form.tg_notifications}
            onChange={(checked) => tab.setForm('tg_notifications', checked)}
            label={t('tgReminders')}
            hint={t('tgNotificationsHint')}
          />
        </StaticConfigBlock>
        <StaticConfigBlock title={t('tgCommandsTitle')}>
          <Switch
            class="pt-3"
            checked={tab.form.tg_auto_register}
            onChange={(checked) => tab.setForm('tg_auto_register', checked)}
            label={t('tgAutoRegister')}
            hint={t('tgAutoRegisterHint')}
          />
          <TelegramCommandMenu />
        </StaticConfigBlock>
      </div>

      <SavePanel
        dirty={tab.dirty()}
        loading={tab.loading()}
        saving={tab.saving()}
        onSave={() => void handleSave().catch(() => undefined)}
        onDiscard={() => {
          setShowValidation(false);
          tab.discard();
        }}
        restartRequired={tab.restartRequired()}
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
