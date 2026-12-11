import { For, Show, createEffect, createSignal, onCleanup, onMount, type Component, type JSX } from 'solid-js';
import { MoreHorizontal } from 'lucide-solid';
import { t, tf, type TKey } from '../i18n';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { Button } from '../components/ui/Button';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { appStatus, reloadStatus } from '../state/config';
import { pushToast } from '../state/toast';
import type { StatusInfo } from '../api/client';
import {
  formatBytes,
  formatCommit,
  formatCount,
  formatDateTime,
  formatDuration,
  formatMhz,
  formatPercent,
  formatRssi,
  formatTemperature,
  formatText,
  formatUptime,
  percentOf,
} from '../utils/format';
import {
  agentStateLabel,
  agentStateTone,
  emphasisTone,
  internetState,
  loadTone,
  mountedLabel,
  mountedTone,
  normalizeServiceState,
  ntpState,
  qualityTone,
  serviceStateLabel,
  serviceStateOf,
  serviceTone,
  signalTone,
  timeSourceLabel,
  usageTone,
  type Tone,
} from '../utils/status';
import { InfoCard, InfoGrid, ProgressBar, StatusText } from '../components/status/primitives';
import { KpiRow, type KpiItem } from '../components/status/KpiRow';
import { MemorySection } from '../components/status/MemorySection';
import { StorageSection } from '../components/status/StorageSection';
import { LlmDiagnostics } from '../components/status/LlmDiagnostics';

const tr = (key: TKey) => t(key) as string;

const REFRESH_OPTIONS = [5, 10, 30] as const;

/** Collapsible section built on <details> so the expanded state survives a
 * refresh (the DOM node is never replaced while data updates). */
const Section: Component<{ title: string; open?: boolean; children: JSX.Element }> = (props) => (
  <details
    open={props.open}
    class="group overflow-hidden rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-surface)]"
  >
    <summary class="flex cursor-pointer list-none items-center justify-between gap-3 px-4 py-3 marker:hidden">
      <span class="text-[0.88rem] font-semibold text-[var(--color-text-primary)]">{props.title}</span>
      <span class="text-[var(--color-text-muted)] transition-transform group-open:rotate-180" aria-hidden="true">
        <svg
          class="h-4 w-4"
          viewBox="0 0 24 24"
          fill="none"
          stroke="currentColor"
          stroke-width="2"
          stroke-linecap="round"
          stroke-linejoin="round"
        >
          <path d="M6 9l6 6 6-6" />
        </svg>
      </span>
    </summary>
    <div class="border-t border-[var(--color-border-subtle)] px-3 py-3 sm:px-4">{props.children}</div>
  </details>
);

const SERVICE_LABEL_KEYS: Record<string, TKey> = {
  web_server: 'statusServiceWebServer',
  llm: 'statusServiceLlm',
  telegram: 'statusServiceTelegram',
  web_im: 'statusServiceWebIm',
  web_search: 'statusServiceSearch',
  scheduler: 'statusServiceScheduler',
  memory: 'statusServiceMemory',
  event_router: 'statusServiceEventRouter',
  mcp: 'statusServiceMcp',
  lua: 'statusServiceLua',
  storage: 'statusServiceStorage',
};

const SERVICE_NAME_KEYS: Record<string, TKey> = {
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

function serviceTitle(name: string, id: string | null | undefined): string {
  const key = (id ? SERVICE_LABEL_KEYS[id] : undefined) ?? SERVICE_NAME_KEYS[name];
  return key ? tr(key) : name;
}

function redactReport(status: StatusInfo): StatusInfo {
  const report = JSON.parse(JSON.stringify(status)) as StatusInfo;
  const network = report.network;
  if (network) {
    network.ssid = null;
    network.ip = null;
    network.mac = null;
    network.gateway = null;
    network.dns = null;
    network.netmask = null;
    network.ap_ssid = null;
    network.ap_ip = null;
    if (network.internet) network.internet.checked_unix_seconds = null;
  }
  report.ip = '';
  report.ap_ssid = '';
  report.ap_ip = '';
  report.report = { redacted: true };
  return report;
}

export const StatusPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const [refreshSeconds, setRefreshSeconds] = createSignal<number>(10);
  const [lastUpdatedAt, setLastUpdatedAt] = createSignal<number | null>(null);
  const [refreshError, setRefreshError] = createSignal('');
  const [refreshing, setRefreshing] = createSignal(false);
  const [pageVisible, setPageVisible] = createSignal(
    typeof document === 'undefined' ? true : document.visibilityState === 'visible',
  );

  let refreshTimer: number | undefined;
  let inFlight = false;
  let disposed = false;
  const abort = new AbortController();

  const current = () => appStatus();
  const device = () => current()?.device ?? null;
  const memory = () => current()?.memory ?? null;
  const internalRam = () => memory()?.internal_ram ?? null;
  const psram = () => memory()?.psram ?? null;
  const processor = () => current()?.processor ?? null;
  const storage = () => current()?.storage ?? null;
  const filesystem = () => storage()?.filesystem ?? null;
  const network = () => current()?.network ?? null;
  const llm = () => current()?.llm ?? null;
  const agent = () => current()?.agent ?? null;
  const services = () => current()?.services ?? [];
  const snapshot = () => current()?.snapshot ?? null;

  const refresh = async (manual = false) => {
    if (inFlight) return;
    inFlight = true;
    setRefreshing(true);
    try {
      const next = await reloadStatus(abort.signal);
      if (disposed) return;
      const stamped =
        next.snapshot?.captured_unix_seconds ??
        next.updated_unix_seconds ??
        next.device?.time?.system_unix_seconds ??
        next.device?.system_time_unix ??
        null;
      setLastUpdatedAt(stamped);
      setRefreshError('');
      if (manual) pushToast(tr('sysInfoReload'), 'success');
    } catch (err) {
      if (disposed || (err as Error).name === 'AbortError') return;
      const message = (err as Error).message || tr('statusRefreshFailed');
      setRefreshError(message);
      if (manual) pushToast(message, 'error');
    } finally {
      inFlight = false;
      if (!disposed) setRefreshing(false);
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
    disposed = true;
    abort.abort();
    if (refreshTimer !== undefined) window.clearInterval(refreshTimer);
    document.removeEventListener('visibilitychange', onVisibilityChange);
  });

  const downloadReport = () => {
    const data = current();
    if (!data) return;
    const blob = new Blob([JSON.stringify(redactReport(data), null, 2)], { type: 'application/json' });
    const url = URL.createObjectURL(blob);
    const link = document.createElement('a');
    link.href = url;
    link.download = `esp-claw-diagnostics-${Date.now()}.json`;
    link.click();
    URL.revokeObjectURL(url);
    pushToast(tr('statusReportDownloaded'), 'success');
  };

  const freeHint = (bytes: number | null | undefined) =>
    bytes === null || bytes === undefined ? undefined : (
      <span class="inline-flex flex-wrap items-baseline gap-1">
        <span>{tr('statusFree')}</span>
        <span class="whitespace-nowrap tabular-nums text-[var(--color-text-secondary)]">{formatBytes(bytes)}</span>
      </span>
    );

  /** Percentages always mean "used"; the suffix makes that explicit. */
  const percentValue = (percent: number | null) =>
    percent === null ? (
      tr('statusNoData')
    ) : (
      <>
        {formatPercent(percent)}
        <span class="ml-1 text-[0.68rem] font-normal text-[var(--color-text-secondary)]">
          {tr('statusUsedSuffix')}
        </span>
      </>
    );

  const cpuLoad = () => processor()?.load?.average_percent ?? processor()?.load_percent ?? null;

  const kpis = (): KpiItem[] => {
    const cpuPercent = cpuLoad();
    const ramPercent = internalRam()?.used_percent ?? percentOf(internalRam()?.used_bytes, internalRam()?.total_bytes);
    const psramAvailable = psram() != null && psram()?.available !== false;
    const psramPercent = psramAvailable
      ? psram()?.used_percent ?? percentOf(psram()?.used_bytes, psram()?.total_bytes)
      : null;
    const storagePercent = filesystem()?.used_percent ?? percentOf(filesystem()?.used_bytes, filesystem()?.total_bytes);
    const rssi = network()?.rssi_dbm ?? null;
    const quality = network()?.signal_quality_percent ?? null;
    return [
      {
        label: tr('statusCpu'),
        value: formatPercent(cpuPercent),
        tone: emphasisTone(loadTone(cpuPercent)),
        percent: cpuPercent,
        barTone: loadTone(cpuPercent),
        hint: tr('statusCpuAverage'),
      },
      {
        label: tr('statusRam'),
        value: percentValue(ramPercent),
        tone: emphasisTone(usageTone(ramPercent)),
        percent: ramPercent,
        barTone: usageTone(ramPercent),
        hint: freeHint(internalRam()?.free_bytes),
      },
      {
        label: tr('statusPsram'),
        value: psramAvailable ? percentValue(psramPercent) : tr('statusStateUnavailable'),
        tone: emphasisTone(usageTone(psramPercent)),
        percent: psramPercent,
        barTone: usageTone(psramPercent),
        hint: psramAvailable ? freeHint(psram()?.free_bytes) : undefined,
      },
      {
        label: tr('statusStorage'),
        value: percentValue(storagePercent),
        tone: emphasisTone(usageTone(storagePercent)),
        percent: storagePercent,
        barTone: usageTone(storagePercent),
        hint: freeHint(filesystem()?.free_bytes),
      },
      {
        label: tr('statusWifiRssi'),
        value: formatRssi(rssi),
        tone: emphasisTone(signalTone(rssi)),
        percent: quality,
        barTone: qualityTone(quality),
        hint: quality === null ? undefined : `${tr('statusSignalQuality')}: ${formatPercent(quality)}`,
      },
      {
        label: tr('statusUptime'),
        value: formatUptime(device()?.uptime_seconds),
      },
    ];
  };

  const coreLoads = () => {
    const cores = processor()?.load?.cores ?? processor()?.core_load_percent ?? [];
    if (cores.length === 0 || !cores.some((value) => value !== null && value !== undefined)) {
      return tr('statusNoData');
    }
    return cores.map((value, index) => `CPU${index} ${formatPercent(value)}`).join(' · ');
  };

  const ntp = () => ntpState(device());
  const ntpHint = () => {
    const source = device()?.time?.source ?? null;
    const lastSync = device()?.time?.ntp?.last_sync_unix_seconds ?? null;
    const parts = [`${tr('statusTimeSource')}: ${timeSourceLabel(source)}`];
    if (lastSync !== null && lastSync !== undefined) {
      parts.push(`${tr('statusLastSync')}: ${formatDateTime(lastSync)}`);
    }
    return parts.join(' · ');
  };

  const wifiState = () =>
    network()?.wifi_connected === true
      ? { label: tr('statusWifiConnected'), tone: 'good' as Tone }
      : network()?.wifi_connected === false
        ? { label: tr('statusWifiDisconnected'), tone: 'warn' as Tone }
        : { label: tr('statusNoData'), tone: 'muted' as Tone };

  const internet = () => internetState(network());

  /** Only actionable warnings; normal Idle states stay neutral. */
  const warnings = (): string[] => {
    const list: string[] = [];
    const ramPercent =
      internalRam()?.used_percent ??
      percentOf(internalRam()?.used_bytes, internalRam()?.total_bytes);
    if (ramPercent !== null && ramPercent !== undefined && ramPercent >= 85) {
      list.push(tf('statusWarningRam', { percent: formatPercent(ramPercent) }));
    }
    const fs = filesystem();
    const fsPercent = fs?.used_percent ?? percentOf(fs?.used_bytes, fs?.total_bytes);
    if (
      (fsPercent !== null && fsPercent !== undefined && fsPercent >= 90) ||
      (fs?.free_bytes !== null && fs?.free_bytes !== undefined && fs.free_bytes < 262144)
    ) {
      list.push(
        tf('statusWarningStorage', {
          free: formatBytes(fs?.free_bytes),
          total: formatBytes(fs?.total_bytes),
        }),
      );
    }
    if (llm()?.last_request_status === 'error') {
      list.push(tr('statusWarningLlm'));
    }
    for (const service of services()) {
      if (service.state === 'error') {
        list.push(tf('statusWarningService', { service: serviceTitle(service.name, service.id) }));
      }
    }
    return list;
  };

  return (
    <TabShell>
      <PageHeader
        title={tr('navStatus')}
        description={tr('pageSubtitle')}
        actions={
          <>
            <Button size="sm" variant="secondary" disabled={refreshing()} onClick={() => void refresh(true)}>
              {refreshing() ? tr('statusRefreshing') : tr('sysInfoReload')}
            </Button>
            <Button size="sm" variant="secondary" onClick={downloadReport} disabled={!current()}>
              {tr('statusDownloadReport')}
            </Button>
            <details class="relative">
              <summary
                class="inline-flex h-8 w-8 cursor-pointer list-none items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-text-secondary)] marker:hidden hover:bg-white/[0.05] hover:text-[var(--color-text-primary)]"
                aria-label={tr('statusMoreActions')}
                title={tr('statusMoreActions')}
              >
                <MoreHorizontal class="h-4 w-4" />
              </summary>
              <div class="absolute right-0 z-20 mt-1 w-48 rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] p-1 shadow-[0_18px_48px_rgba(0,0,0,0.45)]">
                <button
                  type="button"
                  class="flex w-full items-center rounded-[var(--radius-sm)] px-2.5 py-2 text-left text-[0.8rem] text-[var(--color-danger)] hover:bg-[rgba(248,113,113,0.08)]"
                  onClick={() => setConfirmOpen(true)}
                >
                  {tr('sysInfoRestart')}
                </button>
              </div>
            </details>
          </>
        }
      />

      <Show when={warnings().length > 0}>
        <div class="border-b border-[rgba(246,173,85,0.25)] bg-[rgba(246,173,85,0.06)] px-4 py-2.5">
          <ul class="m-0 flex list-none flex-col gap-1 p-0 text-[0.78rem] leading-snug text-[var(--color-orange)]">
            <For each={warnings()}>
              {(warning) => (
                <li class="flex items-start gap-2">
                  <span class="mt-[0.35rem] h-1.5 w-1.5 shrink-0 rounded-full bg-[var(--color-orange)]" />
                  <span class="status-wrap">{warning}</span>
                </li>
              )}
            </For>
          </ul>
        </div>
      </Show>

      <div class="flex flex-wrap items-center justify-between gap-3 border-b border-[var(--color-border-subtle)] px-4 py-2">
        <div class="flex min-w-0 flex-wrap items-center gap-x-4 gap-y-1 text-xs text-[var(--color-text-secondary)]">
          <span class="whitespace-nowrap">
            {tr('statusLastUpdated')}:{' '}
            <span class="tabular-nums text-[var(--color-text-primary)]">
              {formatDateTime(lastUpdatedAt())}
            </span>
          </span>
          <Show when={snapshot()?.age_ms !== null && snapshot()?.age_ms !== undefined}>
            <span class="whitespace-nowrap">
              {tf('statusSampleAge', { age: formatDuration(snapshot()?.age_ms) })}
            </span>
          </Show>
          <Show when={snapshot()?.stale === true}>
            <span class="whitespace-nowrap text-[var(--color-orange)]">{tr('statusSnapshotStale')}</span>
          </Show>
          <Show when={!pageVisible()}>
            <span>{tr('statusAutoPaused')}</span>
          </Show>
          <Show when={refreshError()}>
            <span class="text-[var(--color-danger)] status-wrap">{refreshError()}</span>
          </Show>
        </div>
        <label class="flex items-center gap-2 text-xs text-[var(--color-text-muted)]">
          <span class="whitespace-nowrap">{tr('statusAutoRefresh')}</span>
          <select
            class="w-auto rounded-md border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] px-2 py-1 text-[var(--color-text-primary)]"
            value={refreshSeconds()}
            onChange={(event) => setRefreshSeconds(Number(event.currentTarget.value))}
          >
            <For each={REFRESH_OPTIONS}>
              {(seconds) => (
                <option value={seconds}>
                  {seconds === 5 ? tr('statusRefresh5') : seconds === 10 ? tr('statusRefresh10') : tr('statusRefresh30')}
                </option>
              )}
            </For>
          </select>
        </label>
      </div>

      <Show
        when={current()}
        fallback={
          <div class="p-6 text-center text-sm text-[var(--color-text-muted)]">{tr('statusLoading')}</div>
        }
      >
        <div class="flex flex-col gap-3 p-3 sm:p-4">
          <KpiRow items={kpis()} />

          <Section title={tr('statusDevice')} open>
            <InfoGrid>
              <InfoCard label={tr('statusBoard')} value={formatText(device()?.board)} mono nowrap />
              <InfoCard label={tr('statusSoc')} value={formatText(device()?.soc)} mono nowrap />
              <InfoCard label={tr('statusRevision')} value={formatCount(device()?.chip_revision)} />
              <InfoCard label={tr('statusCores')} value={formatCount(device()?.cores)} />
              <InfoCard
                label={tr('statusFrequency')}
                value={formatMhz(device()?.cpu_frequency_mhz ?? processor()?.frequency_mhz)}
              />
              <InfoCard label={tr('statusFirmware')} value={formatText(device()?.firmware_version)} mono nowrap />
              <InfoCard
                label={tr('statusGitCommit')}
                value={formatCommit(device()?.git_commit)}
                mono
                nowrap
                hint={device()?.git_dirty ? tr('statusBuildDirty') : undefined}
                hintTone="warn"
              />
              <InfoCard label={tr('statusBuildDate')} value={formatText(device()?.build_date)} nowrap />
              <InfoCard label={tr('statusIdfVersion')} value={formatText(device()?.idf_version)} mono nowrap />
              <InfoCard label={tr('statusUptime')} value={formatUptime(device()?.uptime_seconds)} />
              <InfoCard label={tr('statusResetReason')} value={formatText(device()?.reset_reason)} />
              <InfoCard
                label={tr('statusSystemTime')}
                value={formatDateTime(
                  device()?.time?.system_unix_seconds ?? device()?.system_time_unix ?? current()?.updated_unix_seconds,
                )}
                nowrap
              />
              <InfoCard label={tr('statusNtp')} value={ntp().label} tone={ntp().tone} hint={ntpHint()} />
            </InfoGrid>
          </Section>

          <Section title={tr('statusMemory')} open>
            <MemorySection internal={internalRam} psram={psram} />
          </Section>

          <Section title={tr('statusProcessor')}>
            <InfoGrid>
              <InfoCard
                label={tr('statusCpuOverall')}
                value={formatPercent(cpuLoad())}
                hint={
                  cpuLoad() === null ? undefined : (
                    <ProgressBar
                      class="mt-1 w-full"
                      value={cpuLoad()}
                      tone={loadTone(cpuLoad())}
                      label={tr('statusCpuOverall')}
                    />
                  )
                }
              />
              <InfoCard label={tr('statusCpuPerCore')} value={coreLoads()} nowrap />
              <InfoCard label={tr('statusTemperature')} value={formatTemperature(processor()?.temperature_celsius)} nowrap />
              <InfoCard label={tr('statusTasks')} value={formatCount(processor()?.task_count)} />
            </InfoGrid>
          </Section>

          <Section title={tr('statusStorageDetails')} open>
            <StorageSection storage={storage} />
          </Section>

          <Section title={tr('statusNetwork')} open>
            <InfoGrid>
              <InfoCard label={tr('statusWifi')} value={wifiState().label} tone={wifiState().tone} />
              <InfoCard label={tr('statusSsid')} value={formatText(network()?.ssid)} />
              <InfoCard label={tr('statusIp')} value={formatText(network()?.ip)} mono nowrap />
              <InfoCard label={tr('statusMac')} value={formatText(network()?.mac)} mono nowrap />
              <InfoCard label={tr('statusGateway')} value={formatText(network()?.gateway)} mono nowrap />
              <InfoCard label={tr('statusDns')} value={formatText(network()?.dns)} mono nowrap />
              <InfoCard label={tr('statusNetmask')} value={formatText(network()?.netmask)} mono nowrap />
              <InfoCard
                label={tr('statusRssi')}
                value={formatRssi(network()?.rssi_dbm)}
                tone={emphasisTone(signalTone(network()?.rssi_dbm))}
              />
              <InfoCard label={tr('statusSignalQuality')} value={formatPercent(network()?.signal_quality_percent)} />
              <InfoCard
                label={tr('statusChannel')}
                value={formatCount(network()?.channel)}
                hint={network()?.band ? formatText(network()?.band) : undefined}
              />
              <InfoCard label={tr('statusWifiStandard')} value={formatText(network()?.standard)} nowrap />
              <InfoCard label={tr('statusReconnects')} value={formatCount(network()?.reconnect_count)} />
              <InfoCard label={tr('statusInternet')} value={internet().label} tone={internet().tone} />
              <Show when={network()?.ap_active === true}>
                <InfoCard label={`${tr('statusAp')} · ${tr('statusSsid')}`} value={formatText(network()?.ap_ssid)} mono />
                <InfoCard label={`${tr('statusAp')} · ${tr('statusIp')}`} value={formatText(network()?.ap_ip)} mono nowrap />
              </Show>
            </InfoGrid>
          </Section>

          <Section title={tr('statusLlm')} open>
            <LlmDiagnostics llm={llm} />
          </Section>

          <Section title={tr('statusAgent')}>
            <InfoGrid>
              <InfoCard
                label={tr('statusAgentState')}
                value={agentStateLabel(agent()?.state)}
                tone={agentStateTone(agent()?.state)}
              />
              <InfoCard label={tr('statusActiveSessions')} value={formatCount(agent()?.active_sessions)} />
              <InfoCard label={tr('statusMessages')} value={formatCount(agent()?.messages_processed)} />
              <InfoCard label={tr('statusToolCalls')} value={formatCount(agent()?.tool_calls)} />
              <InfoCard label={tr('statusSuccessfulOps')} value={formatCount(agent()?.successful_operations)} />
              <InfoCard label={tr('statusFailedOps')} value={formatCount(agent()?.failed_operations)} />
              <InfoCard label={tr('statusRegisteredTools')} value={formatCount(agent()?.registered_tools)} />
              <InfoCard label={tr('statusRegisteredSkills')} value={formatCount(agent()?.registered_skills)} />
              <InfoCard label={tr('statusQueue')} value={formatCount(agent()?.queue_size)} />
              <InfoCard label={tr('statusScheduledTasks')} value={formatCount(agent()?.scheduled_tasks)} />
              <InfoCard
                label={tr('statusMemoryState')}
                value={
                  agent()?.memory_status
                    ? serviceStateLabel(normalizeServiceState(agent()?.memory_status))
                    : tr('statusNoData')
                }
                tone={
                  agent()?.memory_status
                    ? serviceTone(normalizeServiceState(agent()?.memory_status))
                    : 'muted'
                }
              />
              <Show when={agent()?.memory_health?.state === 'degraded'}>
                <InfoCard
                  span="full"
                  label={tr('statusMemoryHealth')}
                  value={
                    agent()?.memory_health?.detail ||
                    agent()?.memory_health?.last_error ||
                    tr('statusMemoryDegraded')
                  }
                  tone="bad"
                />
              </Show>
            </InfoGrid>
          </Section>

          <Section title={tr('statusServices')} open>
            <Show
              when={services().length > 0}
              fallback={<p class="m-0 text-[0.8rem] text-[var(--color-text-muted)]">{tr('statusNoData')}</p>}
            >
              <div class="grid gap-1.5 sm:grid-cols-2 xl:grid-cols-3">
                <For each={services()}>
                  {(service) => (
                    <div class="flex min-w-0 items-center justify-between gap-3 rounded-[var(--radius-sm)] bg-white/[0.02] px-3 py-1.5">
                      <span class="min-w-0 truncate text-[0.82rem] text-[var(--color-text-primary)]">
                        {serviceTitle(service.name, service.id)}
                      </span>
                      <StatusText
                        label={serviceStateLabel(serviceStateOf(service))}
                        tone={serviceTone(serviceStateOf(service))}
                      />
                    </div>
                  )}
                </For>
              </div>
            </Show>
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
