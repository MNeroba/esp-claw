import { For, Show, createEffect, createSignal, onCleanup, onMount, type Component, type JSX } from 'solid-js';
import { t, type TKey } from '../i18n';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { Button } from '../components/ui/Button';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { appStatus, reloadStatus } from '../state/config';
import { pushToast } from '../state/toast';
import type { StatusInfo } from '../api/client';

const tr = (key: TKey) => t(key) as string;

function valueText(value: string | number | boolean | null | undefined): string {
  if (value === null || value === undefined || value === '') return tr('sysInfoNone');
  if (typeof value === 'boolean') return value ? tr('statusOn') : tr('statusOff');
  return String(value);
}

function formatBytes(bytes: number | null | undefined): string {
  if (bytes === null || bytes === undefined || !Number.isFinite(bytes)) return tr('sysInfoNone');
  if (bytes < 1024) return `${bytes} B`;
  const units = ['KB', 'MB', 'GB'];
  let value = bytes / 1024;
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit++;
  }
  return `${new Intl.NumberFormat(undefined, { maximumFractionDigits: 1 }).format(value)} ${units[unit]}`;
}

function formatPercent(percent: number | null | undefined): string {
  return percent === null || percent === undefined || !Number.isFinite(percent)
    ? tr('sysInfoNone')
    : `${Math.round(percent)}%`;
}

function formatDuration(ms: number | null | undefined): string {
  return ms === null || ms === undefined ? tr('sysInfoNone') : `${ms} ms`;
}

function formatUptime(seconds: number | null | undefined): string {
  if (seconds === null || seconds === undefined) return tr('sysInfoNone');
  const days = Math.floor(seconds / 86400);
  const hours = Math.floor((seconds % 86400) / 3600);
  const minutes = Math.floor((seconds % 3600) / 60);
  return days > 0 ? `${days}d ${hours}h ${minutes}m` : `${hours}h ${minutes}m`;
}

function formatUnixTime(seconds: number | null | undefined): string {
  if (!seconds || seconds < 1600000000) return tr('sysInfoNone');
  return new Date(seconds * 1000).toLocaleString();
}

const InfoRow: Component<{ label: string; value: string; mono?: boolean }> = (props) => (
  <div class="flex items-start justify-between gap-4 rounded-[var(--radius-sm)] border border-transparent bg-white/[0.02] px-3 py-2 hover:border-[var(--color-border-subtle)]">
    <span class="min-w-0 text-[0.76rem] font-semibold uppercase tracking-wider text-[var(--color-text-muted)]">
      {props.label}
    </span>
    <span
      class={[
        'min-w-0 break-all text-right text-[0.88rem] text-[var(--color-text-primary)]',
        props.mono ? 'font-mono' : '',
      ].join(' ')}
    >
      {props.value}
    </span>
  </div>
);

const Section: Component<{ title: string; open?: boolean; children: JSX.Element }> = (props) => (
  <details
    open={props.open}
    class="group overflow-hidden rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-surface)]"
  >
    <summary class="flex cursor-pointer list-none items-center justify-between gap-3 px-4 py-3 font-semibold text-[var(--color-text-primary)] marker:hidden">
      <span>{props.title}</span>
      <span class="text-[var(--color-text-muted)] transition-transform group-open:rotate-180" aria-hidden="true">⌄</span>
    </summary>
    <div class="grid gap-2 border-t border-[var(--color-border-subtle)] p-3 sm:grid-cols-2 lg:grid-cols-3">
      {props.children}
    </div>
  </details>
);

const Kpi: Component<{ label: string; value: string; percent?: number | null }> = (props) => {
  const percent = () => Math.max(0, Math.min(100, props.percent ?? 0));
  return (
    <div class="min-w-0 rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-surface)] p-3">
      <div class="truncate text-[0.72rem] font-semibold uppercase tracking-wider text-[var(--color-text-muted)]">
        {props.label}
      </div>
      <div class="mt-1 truncate text-lg font-semibold text-[var(--color-text-primary)]">{props.value}</div>
      <Show when={props.percent !== null && props.percent !== undefined}>
        <div class="mt-2 h-1.5 overflow-hidden rounded-full bg-white/10">
          <div class="h-full rounded-full bg-[var(--color-accent)] transition-[width]" style={{ width: `${percent()}%` }} />
        </div>
      </Show>
    </div>
  );
};

function serviceTitle(name: string): string {
  const labels: Record<string, string> = {
    'Web Server': 'statusServiceWebServer',
    'LLM Backend': 'statusServiceLlm',
    Telegram: 'statusServiceTelegram',
    'Web IM': 'statusServiceWebIm',
    'Web Search': 'statusServiceSearch',
    Scheduler: 'statusServiceScheduler',
    Memory: 'statusServiceMemory',
    'Event Router': 'statusServiceEventRouter',
    MCP: 'statusServiceMcp',
    'Lua Runtime': 'statusServiceLua',
    Storage: 'statusServiceStorage',
  };
  return labels[name] ? tr(labels[name] as TKey) : name;
}

function serviceState(state: string): string {
  const labels: Record<string, string> = {
    Running: 'statusStateRunning',
    Idle: 'statusStateIdle',
    Disabled: 'statusStateDisabled',
    Error: 'statusStateError',
    Unavailable: 'statusStateUnavailable',
  };
  return labels[state] ? tr(labels[state] as TKey) : state;
}

function agentState(state: string): string {
  const labels: Record<string, string> = {
    Idle: 'statusStateIdle',
    Processing: 'statusAgentProcessing',
    'Waiting for LLM': 'statusAgentWaitingLlm',
    'Executing Tool': 'statusAgentExecutingTool',
    Error: 'statusStateError',
    Unavailable: 'statusStateUnavailable',
  };
  return labels[state] ? tr(labels[state] as TKey) : state;
}

function requestState(state: string | null | undefined): string {
  const labels: Record<string, string> = {
    success: 'statusRequestSuccess',
    error: 'statusRequestError',
    never: 'statusRequestNever',
    unavailable: 'statusRequestUnavailable',
  };
  return state && labels[state] ? tr(labels[state] as TKey) : tr('statusStateUnavailable');
}

function serviceColor(state: string): string {
  if (state === 'Running') return 'text-emerald-400';
  if (state === 'Error') return 'text-red-400';
  if (state === 'Unavailable' || state === 'Disabled') return 'text-[var(--color-text-muted)]';
  return 'text-amber-300';
}

function redactReport(status: StatusInfo): StatusInfo {
  const report = JSON.parse(JSON.stringify(status)) as StatusInfo;
  report.network.ssid = null;
  report.network.ip = null;
  report.network.mac = null;
  report.network.gateway = null;
  report.network.dns = null;
  report.network.netmask = null;
  report.network.ap_ssid = null;
  report.network.ap_ip = null;
  report.ip = '';
  report.ap_ssid = '';
  report.ap_ip = '';
  return report;
}

export const StatusPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const [refreshSeconds, setRefreshSeconds] = createSignal(10);
  const [lastUpdated, setLastUpdated] = createSignal<Date | null>(null);
  const [refreshError, setRefreshError] = createSignal('');
  const [pageVisible, setPageVisible] = createSignal(true);
  let refreshTimer: number | undefined;

  const refresh = async (manual = false) => {
    try {
      const next = await reloadStatus();
      const timestamp = next.updated_unix_seconds;
      setLastUpdated(timestamp && timestamp > 1600000000 ? new Date(timestamp * 1000) : new Date());
      setRefreshError('');
      if (manual) pushToast(t('sysInfoReload') as string, 'success');
    } catch (err) {
      const message = (err as Error).message || tr('statusRefreshFailed');
      setRefreshError(message);
      if (manual) pushToast(message, 'error');
    }
  };

  const scheduleRefresh = () => {
    if (refreshTimer !== undefined) window.clearInterval(refreshTimer);
    refreshTimer = window.setInterval(() => {
      if (document.visibilityState === 'visible') void refresh();
    }, refreshSeconds() * 1000);
  };

  const onVisibilityChange = () => {
    const visible = document.visibilityState === 'visible';
    setPageVisible(visible);
    if (visible) void refresh();
  };

  onMount(() => {
    setPageVisible(document.visibilityState === 'visible');
    scheduleRefresh();
    document.addEventListener('visibilitychange', onVisibilityChange);
    void refresh();
  });
  createEffect(() => {
    refreshSeconds();
    if (refreshTimer !== undefined) scheduleRefresh();
  });
  onCleanup(() => {
    if (refreshTimer !== undefined) window.clearInterval(refreshTimer);
    document.removeEventListener('visibilitychange', onVisibilityChange);
  });

  const downloadReport = () => {
    const current = appStatus();
    if (!current) return;
    const blob = new Blob([JSON.stringify(redactReport(current), null, 2)], { type: 'application/json' });
    const url = URL.createObjectURL(blob);
    const link = document.createElement('a');
    link.href = url;
    link.download = `esp-claw-diagnostics-${Date.now()}.json`;
    link.click();
    URL.revokeObjectURL(url);
    pushToast(tr('statusReportDownloaded'), 'success');
  };

  const current = () => appStatus();
  const internal = () => current()?.memory?.internal_ram;
  const psram = () => current()?.memory?.psram;
  const filesystem = () => current()?.storage?.filesystem;
  const ntpLabel = () => current()?.device?.ntp_status === 'synced'
    ? tr('statusNtpSynced')
    : current()?.device?.ntp_status === 'waiting'
      ? tr('statusNtpWaiting')
      : current()?.device?.ntp_status === 'disabled'
        ? tr('statusNtpDisabled')
      : tr('statusStateUnavailable');

  return (
    <TabShell>
      <PageHeader
        title={t('navStatus') as string}
        description={t('pageSubtitle') as string}
        actions={
          <>
            <Button size="sm" variant="secondary" onClick={() => void refresh(true)}>
              {t('sysInfoReload')}
            </Button>
            <Button size="sm" variant="secondary" onClick={downloadReport} disabled={!current()}>
              {tr('statusDownloadReport')}
            </Button>
            <Button size="sm" variant="secondary" onClick={() => setConfirmOpen(true)}>
              {t('sysInfoRestart')}
            </Button>
          </>
        }
      />

      <div class="mb-4 flex flex-wrap items-center justify-between gap-3 rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-surface)] px-3 py-2">
        <div class="flex flex-wrap items-center gap-x-4 gap-y-1 text-xs text-[var(--color-text-muted)]">
          <span>{tr('statusLastUpdated')}: {lastUpdated()?.toLocaleTimeString() ?? tr('sysInfoNone')}</span>
          <Show when={!pageVisible()}>
            <span>{tr('statusAutoPaused')}</span>
          </Show>
          <Show when={refreshError()}>
            <span class="text-red-400">{refreshError()}</span>
          </Show>
        </div>
        <label class="flex items-center gap-2 text-xs text-[var(--color-text-muted)]">
          <span>{tr('statusAutoRefresh')}</span>
          <select
            class="rounded-md border border-[var(--color-border-subtle)] bg-[var(--color-background)] px-2 py-1 text-[var(--color-text-primary)]"
            value={refreshSeconds()}
            onChange={(event) => setRefreshSeconds(Number(event.currentTarget.value))}
          >
            <option value="5">{tr('statusRefresh5')}</option>
            <option value="10">{tr('statusRefresh10')}</option>
            <option value="30">{tr('statusRefresh30')}</option>
          </select>
        </label>
      </div>

      <Show when={current()} fallback={<div class="rounded-xl border border-[var(--color-border-subtle)] p-6 text-center text-sm text-[var(--color-text-muted)]">{t('statusLoading')}</div>}>
        <div class="mb-4 grid grid-cols-2 gap-2 sm:grid-cols-3 xl:grid-cols-6">
          <Kpi label={tr('statusCpu')} value={formatPercent(current()?.processor?.load_percent)} percent={current()?.processor?.load_percent} />
          <Kpi label={tr('statusRam')} value={`${formatPercent(internal()?.used_percent)} · ${formatBytes(internal()?.free_bytes)}`} percent={internal()?.used_percent} />
          <Kpi label={tr('statusPsram')} value={psram()?.available ? `${formatPercent(psram()?.used_percent)} · ${formatBytes(psram()?.free_bytes)}` : tr('sysInfoNone')} percent={psram()?.used_percent} />
          <Kpi label={tr('statusStorage')} value={`${formatPercent(filesystem()?.total_bytes ? (filesystem()!.used_bytes! * 100) / filesystem()!.total_bytes! : null)} · ${formatBytes(filesystem()?.free_bytes)}`} percent={filesystem()?.total_bytes ? (filesystem()!.used_bytes! * 100) / filesystem()!.total_bytes! : null} />
          <Kpi label={tr('statusWifiRssi')} value={current()?.network?.rssi_dbm == null ? tr('sysInfoNone') : `${current()!.network.rssi_dbm} dBm`} percent={current()?.network?.signal_quality_percent} />
          <Kpi label={tr('statusUptime')} value={formatUptime(current()?.device?.uptime_seconds)} />
        </div>

        <div class="grid gap-3">
          <Section title={tr('statusDevice')} open>
            <InfoRow label={tr('statusBoard')} value={valueText(current()?.device?.board)} />
            <InfoRow label={tr('statusSoc')} value={valueText(current()?.device?.soc)} mono />
            <InfoRow label={tr('statusRevision')} value={valueText(current()?.device?.chip_revision)} />
            <InfoRow label={tr('statusCores')} value={valueText(current()?.device?.cores)} />
            <InfoRow label={tr('statusFrequency')} value={current()?.device?.cpu_frequency_mhz == null ? tr('sysInfoNone') : `${current()!.device.cpu_frequency_mhz} MHz`} />
            <InfoRow label={tr('statusFirmware')} value={valueText(current()?.device?.firmware_version)} />
            <InfoRow label={tr('statusGitCommit')} value={valueText(current()?.device?.git_commit)} mono />
            <InfoRow label={tr('statusBuildDate')} value={valueText(current()?.device?.build_date)} mono />
            <InfoRow label={tr('statusIdfVersion')} value={valueText(current()?.device?.idf_version)} />
            <InfoRow label={tr('statusUptime')} value={formatUptime(current()?.device?.uptime_seconds)} />
            <InfoRow label={tr('statusResetReason')} value={valueText(current()?.device?.reset_reason)} />
            <InfoRow label={tr('statusSystemTime')} value={formatUnixTime(current()?.device?.system_time_unix)} />
            <InfoRow label={tr('statusNtp')} value={ntpLabel()} />
          </Section>

          <Section title={tr('statusMemory')}>
            <InfoRow label={tr('statusRam')} value={`${tr('statusUsed')}: ${formatBytes(internal()?.used_bytes)} / ${tr('statusTotal')}: ${formatBytes(internal()?.total_bytes)}`} />
            <InfoRow label={tr('statusFree')} value={formatBytes(internal()?.free_bytes)} />
            <InfoRow label={tr('statusMinFree')} value={formatBytes(internal()?.minimum_free_bytes)} />
            <InfoRow label={tr('statusLargestBlock')} value={formatBytes(internal()?.largest_free_block_bytes)} />
            <InfoRow label={tr('statusUsage')} value={formatPercent(internal()?.used_percent)} />
            <InfoRow label={tr('statusFragmentation')} value={formatPercent(internal()?.fragmentation_percent)} />
            <InfoRow label={tr('statusFragmentationWarning')} value={valueText(internal()?.fragmentation_warning)} />
            <InfoRow label={tr('statusPsram')} value={psram()?.available ? `${tr('statusUsed')}: ${formatBytes(psram()?.used_bytes)} / ${tr('statusTotal')}: ${formatBytes(psram()?.total_bytes)}` : tr('sysInfoNone')} />
            <InfoRow label={tr('statusFree')} value={formatBytes(psram()?.free_bytes)} />
            <InfoRow label={tr('statusMinFree')} value={formatBytes(psram()?.minimum_free_bytes)} />
            <InfoRow label={tr('statusLargestBlock')} value={formatBytes(psram()?.largest_free_block_bytes)} />
            <InfoRow label={tr('statusUsage')} value={formatPercent(psram()?.used_percent)} />
            <InfoRow label={tr('statusFragmentation')} value={formatPercent(psram()?.fragmentation_percent)} />
            <InfoRow label={tr('statusFragmentationWarning')} value={psram()?.available ? valueText(psram()?.fragmentation_warning) : tr('statusStateUnavailable')} />
          </Section>

          <Section title={tr('statusProcessor')}>
            <InfoRow label={tr('statusCpuOverall')} value={formatPercent(current()?.processor?.load_percent)} />
            <InfoRow label={tr('statusFrequency')} value={current()?.processor?.frequency_mhz == null ? tr('sysInfoNone') : `${current()!.processor.frequency_mhz} MHz`} />
            <InfoRow label={tr('statusTasks')} value={valueText(current()?.processor?.task_count)} />
            <InfoRow label={tr('statusTemperature')} value={current()?.processor?.temperature_celsius == null ? tr('statusStateUnavailable') : `${current()!.processor.temperature_celsius} °C`} />
            <InfoRow label={tr('statusCpuPerCore')} value={(current()?.processor?.core_load_percent ?? []).map((load, index) => `CPU${index}: ${formatPercent(load)}`).join(' · ') || tr('sysInfoNone')} />
          </Section>

          <Section title={tr('statusStorageDetails')}>
            <InfoRow label={tr('statusFlash')} value={formatBytes(current()?.storage?.flash_total_bytes)} />
            <InfoRow label={tr('statusAppPartition')} value={`${valueText(current()?.storage?.app_partition_label)} · ${formatBytes(current()?.storage?.app_partition_bytes)}`} mono />
            <InfoRow label={tr('statusFilesystem')} value={valueText(filesystem()?.type)} />
            <InfoRow label={tr('statusMountPath')} value={valueText(filesystem()?.path)} mono />
            <InfoRow label={tr('statusMounted')} value={valueText(filesystem()?.mounted)} />
            <InfoRow label={tr('statusTotal')} value={formatBytes(filesystem()?.total_bytes)} />
            <InfoRow label={tr('statusUsed')} value={formatBytes(filesystem()?.used_bytes)} />
            <InfoRow label={tr('statusFree')} value={formatBytes(filesystem()?.free_bytes)} />
            <InfoRow label={tr('statusMemoryFiles')} value={formatBytes(filesystem()?.agent_memory_files_bytes)} />
            <InfoRow label={tr('statusHistoryFiles')} value={formatBytes(filesystem()?.conversation_history_bytes)} />
            <div class="sm:col-span-2 lg:col-span-3">
              <div class="mb-2 text-xs font-semibold uppercase tracking-wider text-[var(--color-text-muted)]">{tr('statusPartitions')}</div>
              <div class="grid gap-2 sm:grid-cols-2 lg:grid-cols-3">
                <For each={current()?.storage?.partitions ?? []}>
                  {(partition) => <InfoRow label={`${tr('statusPartitionLabel')} · ${partition.label}`} value={`${formatBytes(partition.used_bytes)} / ${formatBytes(partition.size_bytes)}`} mono />}
                </For>
              </div>
            </div>
          </Section>

          <Section title={tr('statusNetwork')} open>
            <InfoRow label={tr('statusWifi')} value={current()?.network?.wifi_connected ? tr('statusWifiConnected') : tr('statusWifiDisconnected')} />
            <InfoRow label={tr('statusSsid')} value={valueText(current()?.network?.ssid)} mono />
            <InfoRow label={tr('statusIp')} value={valueText(current()?.network?.ip)} mono />
            <InfoRow label={tr('statusMac')} value={valueText(current()?.network?.mac)} mono />
            <InfoRow label={tr('statusGateway')} value={valueText(current()?.network?.gateway)} mono />
            <InfoRow label={tr('statusDns')} value={valueText(current()?.network?.dns)} mono />
            <InfoRow label={tr('statusNetmask')} value={valueText(current()?.network?.netmask)} mono />
            <InfoRow label={tr('statusRssi')} value={current()?.network?.rssi_dbm == null ? tr('sysInfoNone') : `${current()!.network.rssi_dbm} dBm`} />
            <InfoRow label={tr('statusSignalQuality')} value={formatPercent(current()?.network?.signal_quality_percent)} />
            <InfoRow label={tr('statusChannel')} value={valueText(current()?.network?.channel)} />
            <InfoRow label={tr('statusBand')} value={valueText(current()?.network?.band)} />
            <InfoRow label={tr('statusWifiStandard')} value={valueText(current()?.network?.standard)} />
            <InfoRow label={tr('statusReconnects')} value={valueText(current()?.network?.reconnect_count)} />
            <InfoRow label={tr('statusInternet')} value={current()?.network?.internet_connected == null ? tr('statusStateUnavailable') : valueText(current()?.network?.internet_connected)} />
            <Show when={current()?.network?.ap_active}>
              <InfoRow label={`${tr('statusAp')} · ${tr('statusSsid')}`} value={valueText(current()?.network?.ap_ssid)} mono />
              <InfoRow label={`${tr('statusAp')} · ${tr('statusIp')}`} value={valueText(current()?.network?.ap_ip)} mono />
            </Show>
          </Section>

          <Section title={tr('statusLlm')}>
            <InfoRow label={tr('statusProvider')} value={valueText(current()?.llm?.provider)} />
            <InfoRow label={tr('statusModel')} value={valueText(current()?.llm?.model)} mono />
            <InfoRow label={tr('statusBackend')} value={valueText(current()?.llm?.backend_type)} />
            <InfoRow label={tr('statusTools')} value={current()?.llm?.supports_tools ? tr('statusOn') : tr('statusOff')} />
            <InfoRow label={tr('statusVision')} value={current()?.llm?.supports_vision ? tr('statusOn') : tr('statusOff')} />
            <InfoRow label={tr('statusRequestStatus')} value={requestState(current()?.llm?.last_request_status)} />
            <InfoRow label={tr('statusLastSuccess')} value={formatUnixTime(current()?.llm?.last_success_unix_seconds)} />
            <InfoRow label={tr('statusDuration')} value={formatDuration(current()?.llm?.last_duration_ms)} />
            <InfoRow label={tr('statusAverageDuration')} value={formatDuration(current()?.llm?.average_duration_ms)} />
            <InfoRow label={tr('statusSuccessCount')} value={valueText(current()?.llm?.success_count)} />
            <InfoRow label={tr('statusFailureCount')} value={valueText(current()?.llm?.failure_count)} />
            <InfoRow label={tr('statusInputTokens')} value={valueText(current()?.llm?.tokens?.input_total)} />
            <InfoRow label={tr('statusOutputTokens')} value={valueText(current()?.llm?.tokens?.output_total)} />
            <InfoRow label={tr('statusReasoningTokens')} value={valueText(current()?.llm?.tokens?.reasoning_total)} />
            <InfoRow label={tr('statusTotalTokens')} value={valueText(current()?.llm?.tokens?.total)} />
            <InfoRow label={tr('statusLastError')} value={valueText(current()?.llm?.last_error)} />
          </Section>

          <Section title={tr('statusAgent')}>
            <InfoRow label={tr('statusAgentState')} value={current()?.agent?.state ? agentState(current()!.agent.state) : tr('statusStateUnavailable')} />
            <InfoRow label={tr('statusActiveSessions')} value={valueText(current()?.agent?.active_sessions)} />
            <InfoRow label={tr('statusMessages')} value={valueText(current()?.agent?.messages_processed)} />
            <InfoRow label={tr('statusToolCalls')} value={valueText(current()?.agent?.tool_calls)} />
            <InfoRow label={tr('statusSuccessfulOps')} value={valueText(current()?.agent?.successful_operations)} />
            <InfoRow label={tr('statusFailedOps')} value={valueText(current()?.agent?.failed_operations)} />
            <InfoRow label={tr('statusRegisteredTools')} value={valueText(current()?.agent?.registered_tools)} />
            <InfoRow label={tr('statusRegisteredSkills')} value={valueText(current()?.agent?.registered_skills)} />
            <InfoRow label={tr('statusQueue')} value={valueText(current()?.agent?.queue_size)} />
            <InfoRow label={tr('statusScheduledTasks')} value={valueText(current()?.agent?.scheduled_tasks)} />
            <InfoRow label={tr('statusMemoryState')} value={current()?.agent?.memory_status ? serviceState(current()!.agent.memory_status) : tr('statusStateUnavailable')} />
          </Section>

          <Section title={tr('statusServices')}>
            <For each={current()?.services ?? []}>
              {(service) => (
                <div class="flex items-center justify-between gap-3 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-white/[0.02] px-3 py-2">
                  <span class="text-sm text-[var(--color-text-primary)]">{serviceTitle(service.name)}</span>
                  <span class={`text-xs font-semibold ${serviceColor(service.status)}`}>{serviceState(service.status)}</span>
                </div>
              )}
            </For>
          </Section>
        </div>
      </Show>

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
