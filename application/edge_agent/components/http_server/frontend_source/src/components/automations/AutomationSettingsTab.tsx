import { LoaderCircle, RefreshCw } from 'lucide-solid';
import { createEffect, createSignal, For, on, onMount, Show, type Component } from 'solid-js';

import {
  fetchAutomationLegacy,
  fetchAutomationSettings,
  type AutomationSettings,
  type AutomationSummary,
  type LegacySchedulerEntry,
} from '../../api/client';
import { t, tf } from '../../i18n';
import {
  AUTOMATION_PLACEHOLDER,
  automationErrorText,
  formatDateTimeMs,
  formatLegacySchedule,
  legacyStatusLabel,
} from '../../utils/automations';
import { formatBytes, formatCount } from '../../utils/format';
import { usageTone } from '../../utils/status';
import { Banner } from '../ui/Banner';
import { Button } from '../ui/Button';
import { InfoCard, InfoGrid, ProgressBar } from '../status/primitives';
import { EmptyState, StatusBadge, type AutomationTone } from './shared';
import { automationsRevision } from '../../state/automations';

function legacyTone(status: string): AutomationTone {
  switch (status) {
    case 'running':
      return 'warn';
    case 'error':
      return 'bad';
    case 'completed':
      return 'good';
    case 'paused':
      return 'warn';
    case 'disabled':
      return 'muted';
    default:
      return 'neutral';
  }
}

export const AutomationSettingsTab: Component<{ summary: AutomationSummary | null }> = (props) => {
  const [settings, setSettings] = createSignal<AutomationSettings | null>(null);
  const [legacy, setLegacy] = createSignal<LegacySchedulerEntry[]>([]);
  const [loading, setLoading] = createSignal(true);
  const [legacyLoading, setLegacyLoading] = createSignal(true);
  const [error, setError] = createSignal<string | null>(null);
  const [legacyError, setLegacyError] = createSignal<string | null>(null);

  const loadSettings = async () => {
    setLoading(true);
    setError(null);
    try {
      setSettings(await fetchAutomationSettings());
    } catch (err) {
      setError(automationErrorText(err, t('automationsRequestFailed') as string));
    } finally {
      setLoading(false);
    }
  };

  const loadLegacy = async () => {
    setLegacyLoading(true);
    setLegacyError(null);
    try {
      const response = await fetchAutomationLegacy();
      setLegacy(Array.isArray(response.items) ? response.items : []);
    } catch (err) {
      setLegacyError(automationErrorText(err, t('automationsRequestFailed') as string));
    } finally {
      setLegacyLoading(false);
    }
  };

  const refresh = () => {
    void loadSettings();
    void loadLegacy();
  };

  onMount(refresh);

  // A draft confirmed in Web Chat changes scheduler counters and storage use.
  createEffect(
    on(
      automationsRevision,
      () => {
        void loadSettings();
      },
      { defer: true },
    ),
  );

  const historyPercent = () => {
    const current = settings();
    if (!current || current.history_limit_bytes <= 0) return null;
    return Math.max(0, Math.min(100, (current.history_bytes / current.history_limit_bytes) * 100));
  };

  const schedulerMax = () =>
    settings()?.scheduler_max_items ??
    props.summary?.scheduler_max_items ??
    settings()?.max_items ??
    32;

  const schedulerEnabled = () => settings()?.scheduler_enabled ?? props.summary?.enabled ?? 0;

  const schedulerPercent = () => {
    const max = schedulerMax();
    if (!(max > 0)) return null;
    return Math.max(0, Math.min(100, (schedulerEnabled() / max) * 100));
  };

  const storageTotal = () =>
    settings()?.storage_total_bytes ?? props.summary?.storage_total_bytes ?? null;

  const storageFree = () =>
    settings()?.storage_free_bytes ?? props.summary?.storage_free_bytes ?? null;

  const storageWarning = () =>
    (settings()?.storage_warning ?? props.summary?.storage_warning ?? false) === true;

  const storageWarningText = () =>
    tf('automationsSettingsStorageWarning', {
      free: formatBytes(storageFree()),
      total: formatBytes(storageTotal()),
    });

  const dataStorageText = () => `${formatBytes(storageFree())} / ${formatBytes(storageTotal())}`;

  return (
    <div class="flex flex-col gap-4 p-4">
      <div class="flex flex-wrap items-start justify-between gap-3">
        <p class="m-0 max-w-2xl text-[0.8rem] leading-relaxed text-[var(--color-text-muted)]">
          {t('automationsSettingsDescription')}
        </p>
        <Button
          variant="secondary"
          size="sm"
          onClick={refresh}
          disabled={loading() || legacyLoading()}
        >
          <RefreshCw
            class={loading() || legacyLoading() ? 'h-3.5 w-3.5 animate-spin' : 'h-3.5 w-3.5'}
          />
          {t('automationsSettingsRefresh')}
        </Button>
      </div>

      <Show when={error()}>
        <div class="flex flex-wrap items-center justify-between gap-2">
          <Banner kind="error" message={error() ?? undefined} class="min-w-0 flex-1" />
          <Button variant="secondary" size="sm" onClick={() => void loadSettings()}>
            {t('automationsRefresh')}
          </Button>
        </div>
      </Show>

      <Show when={storageWarning()}>
        <Banner kind="warning" message={storageWarningText()} />
      </Show>

      <Show
        when={settings()}
        fallback={
          <Show when={loading()}>
            <div class="flex items-center justify-center gap-2 py-10 text-[0.85rem] text-[var(--color-text-muted)]">
              <LoaderCircle class="h-4 w-4 animate-spin" />
              {t('automationsLoading')}
            </div>
          </Show>
        }
      >
        {(current) => (
          <>
            <Show when={!current().time_valid}>
              <Banner kind="info" message={t('automationsSettingsTimeInvalidHint') as string} />
            </Show>

            <section class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] p-3">
              <h3 class="m-0 mb-2 text-[0.72rem] font-bold uppercase tracking-[0.1em] text-[var(--color-accent-soft)]">
                {t('automationsSettingsAutomationCounters')}
              </h3>
              <InfoGrid>
                <InfoCard
                  label={t('automationsStatTotal') as string}
                  value={props.summary ? formatCount(props.summary.total) : '—'}
                />
                <InfoCard
                  label={t('automationsStatActive') as string}
                  value={props.summary ? formatCount(props.summary.enabled) : '—'}
                />
                <InfoCard
                  label={t('automationsStatRunning') as string}
                  value={props.summary ? formatCount(props.summary.running) : '—'}
                />
                <InfoCard
                  label={t('automationsStatPaused') as string}
                  value={props.summary ? formatCount(props.summary.paused) : '—'}
                />
                <InfoCard
                  label={t('automationsStatFailed') as string}
                  value={props.summary ? formatCount(props.summary.failed) : '—'}
                />
              </InfoGrid>
            </section>

            <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] p-3">
              <InfoGrid>
                <InfoCard
                  label={t('automationsSettingsTimeValid') as string}
                  value={
                    <StatusBadge
                      label={
                        current().time_valid
                          ? (t('automationsYes') as string)
                          : (t('automationsNo') as string)
                      }
                      tone={current().time_valid ? 'good' : 'bad'}
                    />
                  }
                />
                <InfoCard
                  label={t('automationsSettingsNow') as string}
                  value={
                    current().time_valid
                      ? formatDateTimeMs(current().now_ms)
                      : AUTOMATION_PLACEHOLDER
                  }
                />
                <InfoCard
                  label={t('automationsSettingsTimezone') as string}
                  value={current().timezone || '—'}
                  mono
                />
                <InfoCard
                  label={t('automationsSettingsSchedulerTotal') as string}
                  value={formatCount(current().scheduler_total)}
                />
                <InfoCard
                  label={t('automationsSettingsSchedulerEnabled') as string}
                  value={formatCount(current().scheduler_enabled)}
                />
                <InfoCard
                  label={t('automationsSettingsSchedulerLimit') as string}
                  value={`${formatCount(schedulerEnabled())} / ${formatCount(schedulerMax())}`}
                  tone={usageTone(schedulerPercent())}
                />
                <InfoCard
                  label={t('automationsSettingsQueueDepth') as string}
                  value={formatCount(current().queue_depth)}
                />
                <InfoCard
                  label={t('automationsSettingsNext') as string}
                  value={formatDateTimeMs(current().next_ms)}
                />
                <InfoCard
                  label={t('automationsSettingsHistoryPerTask') as string}
                  value={formatCount(current().history_per_task)}
                />
                <InfoCard
                  label={t('automationsSettingsHistoryLimit') as string}
                  value={formatBytes(current().history_limit_bytes)}
                />
              </InfoGrid>
            </div>

            <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] p-3">
              <div class="flex flex-wrap items-center justify-between gap-2">
                <h3 class="m-0 text-[0.72rem] font-bold uppercase tracking-[0.1em] text-[var(--color-accent-soft)]">
                  {t('automationsSettingsStorage')}
                </h3>
                <span class="text-[0.75rem] text-[var(--color-text-secondary)] tabular-nums">
                  {formatBytes(current().history_bytes)} /{' '}
                  {formatBytes(current().history_limit_bytes)}
                </span>
              </div>
              <ProgressBar
                class="mt-2"
                value={historyPercent()}
                tone={usageTone(historyPercent())}
                label={t('automationsSettingsHistoryBytes') as string}
              />
              <div class="mt-3 grid gap-2 sm:grid-cols-3">
                <div class="rounded-[var(--radius-sm)] bg-white/[0.02] px-3 py-2">
                  <div class="text-[0.7rem] text-[var(--color-text-secondary)]">
                    {t('automationsSettingsHistoryBytes')}
                  </div>
                  <div class="mt-0.5 text-[0.86rem] font-medium tabular-nums text-[var(--color-text-primary)]">
                    {formatBytes(current().history_bytes)}
                  </div>
                </div>
                <div class="rounded-[var(--radius-sm)] bg-white/[0.02] px-3 py-2">
                  <div class="text-[0.7rem] text-[var(--color-text-secondary)]">
                    {t('automationsSettingsDefsBytes')}
                  </div>
                  <div class="mt-0.5 text-[0.86rem] font-medium tabular-nums text-[var(--color-text-primary)]">
                    {formatBytes(current().defs_bytes)}
                  </div>
                </div>
                <div class="rounded-[var(--radius-sm)] bg-white/[0.02] px-3 py-2">
                  <div class="text-[0.7rem] text-[var(--color-text-secondary)]">
                    {t('automationsSettingsDataStorage')}
                  </div>
                  <div
                    class={[
                      'mt-0.5 text-[0.86rem] font-medium tabular-nums',
                      storageWarning()
                        ? 'text-[var(--color-orange)]'
                        : 'text-[var(--color-text-primary)]',
                    ].join(' ')}
                    title={dataStorageText()}
                  >
                    {dataStorageText()}
                  </div>
                </div>
              </div>
            </div>
          </>
        )}
      </Show>

      <section class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] p-3">
        <div class="flex flex-wrap items-start justify-between gap-2">
          <div class="min-w-0">
            <h3 class="m-0 text-[0.72rem] font-bold uppercase tracking-[0.1em] text-[var(--color-accent-soft)]">
              {t('automationsSettingsLegacyTitle')}
            </h3>
            <p class="m-0 mt-1 max-w-2xl text-[0.74rem] leading-snug text-[var(--color-text-muted)]">
              {t('automationsSettingsLegacyHint')}
            </p>
          </div>
          <div class="flex items-center gap-2">
            <StatusBadge label={t('automationsSettingsLegacyReadOnly') as string} tone="muted" />
            <Button
              variant="ghost"
              size="xs"
              onClick={() => void loadLegacy()}
              disabled={legacyLoading()}
            >
              <RefreshCw class={legacyLoading() ? 'h-3.5 w-3.5 animate-spin' : 'h-3.5 w-3.5'} />
              {t('automationsRefresh')}
            </Button>
          </div>
        </div>

        <Show when={legacyError()}>
          <div class="mt-3">
            <Banner kind="error" message={legacyError() ?? undefined} />
          </div>
        </Show>

        <div class="mt-3">
          <Show
            when={legacy().length > 0}
            fallback={
              <Show
                when={!legacyLoading()}
                fallback={
                  <div class="flex items-center justify-center gap-2 py-6 text-[0.8rem] text-[var(--color-text-muted)]">
                    <LoaderCircle class="h-4 w-4 animate-spin" />
                    {t('automationsLoading')}
                  </div>
                }
              >
                <Show
                  when={legacyError()}
                  fallback={<EmptyState>{t('automationsSettingsLegacyEmpty')}</EmptyState>}
                >
                  <EmptyState>{t('automationsSettingsLegacyLoadFailed')}</EmptyState>
                </Show>
              </Show>
            }
          >
            <div class="overflow-x-auto rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)]">
              <table class="w-full min-w-[760px] border-collapse text-left">
                <thead>
                  <tr class="bg-[var(--color-bg-card)]">
                    <th class="px-3 py-2 text-[0.66rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsSettingsLegacyColId')}
                    </th>
                    <th class="px-3 py-2 text-[0.66rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsSettingsLegacyColEvent')}
                    </th>
                    <th class="px-3 py-2 text-[0.66rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsSettingsLegacyColSchedule')}
                    </th>
                    <th class="w-[8rem] px-3 py-2 text-[0.66rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsSettingsLegacyColState')}
                    </th>
                    <th class="w-[10rem] px-3 py-2 text-[0.66rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsSettingsLegacyColNext')}
                    </th>
                    <th class="w-[10rem] px-3 py-2 text-[0.66rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsSettingsLegacyColLast')}
                    </th>
                    <th class="w-[5rem] px-3 py-2 text-[0.66rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsSettingsLegacyColRuns')}
                    </th>
                  </tr>
                </thead>
                <tbody>
                  <For each={legacy()}>
                    {(entry) => (
                      <tr class="border-t border-[var(--color-border-subtle)] align-top">
                        <td class="max-w-[10rem] px-3 py-2">
                          <span
                            class="block truncate font-mono text-[0.7rem] text-[var(--color-text-secondary)]"
                            title={entry.id}
                          >
                            {entry.id}
                          </span>
                        </td>
                        <td class="max-w-[13rem] px-3 py-2">
                          <span
                            class="block truncate text-[0.78rem] text-[var(--color-text-primary)]"
                            title={entry.text}
                          >
                            {entry.text || entry.event_type || '—'}
                          </span>
                          <span
                            class="block truncate font-mono text-[0.64rem] text-[var(--color-text-muted)]"
                            title={entry.event_type}
                          >
                            {entry.event_type || '—'}
                          </span>
                        </td>
                        <td class="px-3 py-2 text-[0.76rem] text-[var(--color-text-secondary)]">
                          {formatLegacySchedule(entry)}
                        </td>
                        <td class="px-3 py-2">
                          <StatusBadge
                            label={legacyStatusLabel(entry.status)}
                            tone={legacyTone(entry.status)}
                          />
                        </td>
                        <td class="px-3 py-2 text-[0.76rem] text-[var(--color-text-secondary)] tabular-nums">
                          {formatDateTimeMs(entry.next_fire_ms)}
                        </td>
                        <td class="px-3 py-2 text-[0.76rem] text-[var(--color-text-secondary)] tabular-nums">
                          {formatDateTimeMs(entry.last_fire_ms)}
                        </td>
                        <td class="px-3 py-2 text-[0.76rem] text-[var(--color-text-secondary)] tabular-nums">
                          {formatCount(entry.run_count)}
                        </td>
                      </tr>
                    )}
                  </For>
                </tbody>
              </table>
            </div>
          </Show>
        </div>
      </section>
    </div>
  );
};
