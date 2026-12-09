import { createEffect, createSignal, Show, type Component } from 'solid-js';
import { t, type TKey } from '../i18n';
import type { AppConfig } from '../api/client';
import { createConfigTab } from '../state/configTab';
import { appStatus } from '../state/config';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { TextInput, SelectInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Banner } from '../components/ui/Banner';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { StatusText } from '../components/status/primitives';
import { pushToast } from '../state/toast';

type BasicForm = {
  wifi_ssid: string;
  wifi_password: string;
  ap_ssid: string;
  ap_password: string;
  ap_behavior: string;
};

export const BasicPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const tab = createConfigTab<BasicForm>({
    tab: 'basic',
    groups: ['wifi'],
    toForm: (config: Partial<AppConfig>) => ({
      wifi_ssid: config.wifi_ssid ?? '',
      wifi_password: config.wifi_password ?? '',
      ap_ssid: config.ap_ssid ?? '',
      ap_password: config.ap_password ?? '',
      ap_behavior: config.ap_behavior ?? 'keep',
    }),
    fromForm: (form) => ({
      wifi_ssid: form.wifi_ssid.trim(),
      wifi_password: form.wifi_password,
      ap_ssid: form.ap_ssid.trim(),
      ap_password: form.ap_password,
      ap_behavior: form.ap_behavior,
    }),
  });
  const [validationError, setValidationError] = createSignal<TKey | null>(null);
  const [confirmOpen, setConfirmOpen] = createSignal(false);

  createEffect(() => {
    void tab.form.wifi_ssid;
    void tab.form.wifi_password;
    void tab.form.ap_ssid;
    void tab.form.ap_password;
    setValidationError(null);
  });

  const validate = (): TKey | null => {
    const bytes = (value: string) => new TextEncoder().encode(value).length;
    const validPassword = (value: string) => !value || (bytes(value) >= 8 && bytes(value) <= 63);
    if (bytes(tab.form.wifi_ssid.trim()) > 31) return 'wifiValidationSsidLength';
    if (bytes(tab.form.ap_ssid.trim()) > 32) return 'apValidationSsidLength';
    if (!validPassword(tab.form.wifi_password)) return 'wifiValidationPasswordLength';
    if (!validPassword(tab.form.ap_password)) return 'apValidationPasswordLength';
    return null;
  };

  const handleSave = async () => {
    const key = validate();
    if (key) {
      setValidationError(key);
      pushToast(t(key), 'error', 5000);
      return;
    }
    if (await tab.save() && tab.restartRequired()) setConfirmOpen(true);
  };

  const connected = () => appStatus()?.network?.wifi_connected ?? appStatus()?.wifi_connected;
  const stationSummary = () => [appStatus()?.network?.ssid, appStatus()?.network?.ip ?? appStatus()?.ip]
    .filter(Boolean).join(' · ');
  const apActive = () => appStatus()?.network?.ap_active ?? appStatus()?.ap_active;
  const apSummary = () => [appStatus()?.network?.ap_ssid ?? appStatus()?.ap_ssid,
    appStatus()?.network?.ap_ip ?? appStatus()?.ap_ip].filter(Boolean).join(' · ');
  return (
    <TabShell>
      <PageHeader title={t('navBasic')} />
      <Show when={validationError() || tab.error()}>
        <div class="px-5 pt-4">
          <Banner kind="error" message={validationError() ? t(validationError()!) : tab.error() ?? undefined} />
        </div>
      </Show>
      <fieldset
        disabled={tab.loading() || tab.saving()}
        class="m-0 min-w-0 border-0 p-0 divide-y divide-[var(--color-border-subtle)] mt-2 disabled:opacity-60"
      >
        <StaticConfigBlock title={t('networkStation')}>
          <div class="flex flex-wrap items-center gap-x-3 gap-y-1 py-2 text-xs text-[var(--color-text-secondary)]">
            <StatusText label={connected() == null ? t('statusNoData') : connected() ? t('statusWifiConnected') : t('statusWifiDisconnected')}
              tone={connected() == null ? 'muted' : connected() ? 'good' : 'warn'} />
            <Show when={connected()}>{stationSummary()}</Show>
          </div>
          <div class="grid gap-3 sm:grid-cols-2 pt-2">
            <TextInput
              label={t('wifiSsid')}
              autocomplete="off"
              value={tab.form.wifi_ssid}
              onInput={(event) => tab.setForm('wifi_ssid', event.currentTarget.value)}
            />
            <TextInput
              type="password"
              label={t('wifiPassword')}
              autocomplete="new-password"
              value={tab.form.wifi_password}
              onInput={(event) => tab.setForm('wifi_password', event.currentTarget.value)}
            />
          </div>
        </StaticConfigBlock>
        <StaticConfigBlock title={t('statusAp')}>
          <div class="flex flex-wrap items-center gap-x-3 gap-y-1 py-2 text-xs text-[var(--color-text-secondary)]">
            <StatusText label={apActive() == null ? t('statusNoData') : apActive() ? t('networkApActive') : t('statusStateDisabled')}
              tone={apActive() ? 'good' : 'muted'} />
            <Show when={apActive()}>{apSummary()}</Show>
          </div>
          <div class="grid gap-3 sm:grid-cols-2 pt-2">
            <TextInput
              label={t('apName')}
              autocomplete="off"
              hint={t('apAutoName')}
              value={tab.form.ap_ssid}
              onInput={(event) => tab.setForm('ap_ssid', event.currentTarget.value)}
            />
            <TextInput
              type="password"
              label={t('apPassword')}
              autocomplete="new-password"
              hint={t('apPasswordHint') as string}
              value={tab.form.ap_password}
              onInput={(event) => tab.setForm('ap_password', event.currentTarget.value)}
            />
            <SelectInput
              label={t('apBehavior')}
              value={tab.form.ap_behavior}
              onInput={(event) => tab.setForm('ap_behavior', event.currentTarget.value)}
            >
              <option value="keep">{t('apBehaviorKeep') as string}</option>
              <option value="close_on_sta">{t('apBehaviorCloseOnSta') as string}</option>
            </SelectInput>
          </div>
        </StaticConfigBlock>
      </fieldset>
      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        loading={tab.loading()}
        restartRequired={tab.restartRequired()}
        onSave={() => handleSave().catch(() => undefined)}
        onDiscard={tab.discard}
        note={tab.dirty() ? t('restartHint') : undefined}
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
