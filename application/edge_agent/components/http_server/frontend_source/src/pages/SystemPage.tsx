import { createSignal, Show, type Component } from 'solid-js';
import { t } from '../i18n';
import { appStatus } from '../state/config';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { InfoCard, InfoGrid } from '../components/status/primitives';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { IndicatorSettings } from '../components/system/IndicatorSettings';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { TextInput } from '../components/ui/FormField';
import { PageHeader } from '../components/ui/PageHeader';
import { SavePanel } from '../components/ui/SavePanel';
import { formatText, formatUptime } from '../utils/format';

export const SystemPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const tab = createConfigTab<{ time_timezone: string; led_indicator: string }>({
    tab: 'system',
    groups: ['time', 'indicator'],
    toForm: (config) => ({
      time_timezone: config.time_timezone ?? '',
      led_indicator: config.led_indicator ?? '',
    }),
    fromForm: (form) => ({
      time_timezone: form.time_timezone.trim(),
      led_indicator: form.led_indicator,
    }),
  });
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const device = () => appStatus()?.device;
  const handleSave = async () => {
    const timezoneChanged = tab.pendingPatch().time_timezone !== undefined;
    if (await tab.save() && timezoneChanged && tab.restartRequired()) setConfirmOpen(true);
  };

  return (
    <TabShell>
      <PageHeader title={t('navSystem')} />
      <Show when={tab.error()}>
        {(error) => <div class="px-5 pt-4"><Banner kind="error" message={error()} /></div>}
      </Show>
      <StaticConfigBlock title={t('timezone')}>
        <TextInput
          label="POSIX TZ"
          placeholder={t('timezonePlaceholder')}
          hint={t('timezoneHelp')}
          value={tab.form.time_timezone}
          maxLength={31}
          disabled={tab.loading() || tab.saving()}
          onInput={(event) => tab.setForm('time_timezone', event.currentTarget.value)}
        />
      </StaticConfigBlock>
      <Show when={device()?.status_indicator?.supported === true}>
        <StaticConfigBlock title={t('indicatorTitle')}>
          <IndicatorSettings
            value={tab.form.led_indicator}
            status={device()?.status_indicator}
            disabled={tab.loading() || tab.saving()}
            onChange={(value) => tab.setForm('led_indicator', value)}
          />
        </StaticConfigBlock>
      </Show>
      <StaticConfigBlock title={t('statusDevice')}>
        <InfoGrid>
          <InfoCard label={t('statusBoard')} value={formatText(device()?.board)} />
          <InfoCard label={t('statusFirmware')} value={formatText(device()?.firmware_version)} />
          <InfoCard label={t('statusUptime')} value={formatUptime(device()?.uptime_seconds)} />
        </InfoGrid>
        <Button class="mt-3" variant="secondary" onClick={() => setConfirmOpen(true)}>
          {t('sysInfoRestart')}
        </Button>
      </StaticConfigBlock>
      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        loading={tab.loading()}
        restartRequired={tab.restartRequired()}
        onSave={() => void handleSave().catch(() => undefined)}
        onDiscard={tab.discard}
        note={tab.pendingPatch().time_timezone !== undefined ? t('restartHint') : undefined}
      />
      <RestartConfirmModal
        open={confirmOpen()}
        onClose={() => setConfirmOpen(false)}
        onConfirm={() => {
          setConfirmOpen(false);
          props.onRestartRequest();
        }}
      />
    </TabShell>
  );
};
