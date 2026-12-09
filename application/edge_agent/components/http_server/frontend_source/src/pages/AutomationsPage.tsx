import {
  createEffect,
  createSignal,
  For,
  on,
  onCleanup,

  Show,
  type Component,
} from 'solid-js';

import {
  fetchAutomations,
  fetchAutomationSummary,
  type AutomationItem,
  type AutomationSummary,
  type AutomationWorkerRuntime,
} from '../api/client';
import { t, tf, type TKey } from '../i18n';
import { Plus } from 'lucide-solid';
import { formatBytes, formatCount } from '../utils/format';
import {
  automationErrorText,
  formatDateTimeMs,
  type TaskStateFilter,
} from '../utils/automations';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { AutomationHistoryTab } from '../components/automations/AutomationHistoryTab';
import { AutomationSettingsTab } from '../components/automations/AutomationSettingsTab';
import { AutomationTasksTab } from '../components/automations/AutomationTasksTab';
import { StatCard } from '../components/automations/shared';
import { automationsRevision } from '../state/automations';

const ACTIVE_POLL_MS = 3_000;
const IDLE_POLL_MS = 15_000;
const TASK_LIMIT = 100;
/** Warn before the scheduler runs out of slots. */
const SCHEDULER_WARNING_RATIO = 0.85;

type SectionTab = 'tasks' | 'history' | 'settings';

type TabDefinition = { id: SectionTab; labelKey: TKey };

const TABS: TabDefinition[] = [
  { id: 'tasks', labelKey: 'automationsTabTasks' },
  { id: 'history', labelKey: 'automationsTabHistory' },
  { id: 'settings', labelKey: 'automationsTabSettings' },
];

type HistoryFocus = { automationId: string | null; nonce: number };

export const AutomationsPage: Component<{ active: boolean }> = (props) => {
  const [activeTab, setActiveTab] = createSignal<SectionTab>('tasks');
  const [summary, setSummary] = createSignal<AutomationSummary | null>(null);
  const [summaryError, setSummaryError] = createSignal<string | null>(null);
  const [tasks, setTasks] = createSignal<AutomationItem[]>([]);
  const [runtime, setRuntime] = createSignal<AutomationWorkerRuntime | null>(null);
  const [tasksLoading, setTasksLoading] = createSignal(true);
  const [tasksError, setTasksError] = createSignal<string | null>(null);
  const [stateFilter, setStateFilter] = createSignal<TaskStateFilter>('all');
  const [kpiExpanded, setKpiExpanded] = createSignal(false);
  const [createNonce, setCreateNonce] = createSignal(0);
  const [historyFocus, setHistoryFocus] = createSignal<HistoryFocus>({
    automationId: null,
    nonce: 0,
  });
  let summaryBusy = false;
  let tasksBusy = false;
  let summarySeq = 0;
  let tasksSeq = 0;
  let mounted = true;
  let pollTimer: number | null = null;

  const loadSummary = async () => {
    if (summaryBusy) return;
    summaryBusy = true;
    const seq = ++summarySeq;
    try {
      const response = await fetchAutomationSummary();
      if (!mounted || seq !== summarySeq) return;
      setSummary(response);
      setSummaryError(null);
    } catch (error) {
      if (!mounted || seq !== summarySeq) return;
      // Keep the last known KPIs visible; the page marks them stale instead of
      // replacing the dashboard with zeros on a transient network failure.
      setSummaryError(automationErrorText(error, t('automationsRequestFailed') as string));
    } finally {
      summaryBusy = false;
    }
  };

  const loadTasks = async (options?: { initial?: boolean }) => {
    if (tasksBusy) return;
    tasksBusy = true;
    const seq = ++tasksSeq;
    if (options?.initial) setTasksLoading(true);
    try {
      const response = await fetchAutomations({ offset: 0, limit: TASK_LIMIT });
      if (seq !== tasksSeq || !mounted) return;
      setTasks(Array.isArray(response.items) ? response.items : []);
      setRuntime(response.runtime ?? null);
      setTasksError(null);
    } catch (error) {
      if (seq !== tasksSeq || !mounted) return;
      setTasksError(automationErrorText(error, t('automationsRequestFailed') as string));
    } finally {
      if (seq === tasksSeq && mounted) setTasksLoading(false);
    }
  };

  const refreshAll = async (options?: { initial?: boolean }) => {
    await Promise.allSettled([loadSummary(), loadTasks(options)]);
  };

  const schedulePoll = () => {
    if (pollTimer !== null) window.clearTimeout(pollTimer);
    if (!props.active || !mounted) return;
    const active =
      (summary()?.running ?? 0) > 0 ||
      (summary()?.queued ?? 0) > 0 ||
      (runtime()?.queue_depth ?? 0) > 0;
    pollTimer = window.setTimeout(async () => {
      if (props.active && !document.hidden) await refreshAll();
      if (mounted) schedulePoll();
    }, active ? ACTIVE_POLL_MS : IDLE_POLL_MS);
  };

  const handleChanged = () => {
    void refreshAll();
  };

  const schedulerUsed = () => {
    const current = summary();
    if (!current) return 0;
    return current.scheduler_used ?? current.scheduler_total ??
      Math.max(current.total, current.enabled);
  };

  const schedulerMax = () => {
    const current = summary();
    if (!current) return 0;
    return current.scheduler_max ?? current.scheduler_max_items ?? 0;
  };

  const schedulerFree = () => {
    const current = summary();
    if (!current) return 0;
    const free = current.scheduler_free;
    return typeof free === 'number' ? free : Math.max(0, schedulerMax() - schedulerUsed());
  };

  const schedulerManaged = () => summary()?.scheduler_managed ?? summary()?.total ?? 0;

  const schedulerLegacy = () =>
    summary()?.scheduler_legacy ?? Math.max(0, schedulerUsed() - schedulerManaged());

  const schedulerFull = () => {
    const max = schedulerMax();
    return max > 0 && schedulerUsed() >= max;
  };

  const schedulerNear = () => {
    const max = schedulerMax();
    if (max <= 0 || schedulerFull()) return false;
    return schedulerUsed() >= Math.ceil(max * SCHEDULER_WARNING_RATIO);
  };

  const schedulerCapacityText = () =>
    tf('automationsSchedulerCapacity', {
      used: formatCount(schedulerUsed()),
      max: formatCount(schedulerMax()),
    });

  const schedulerCapacityDetail = () =>
    tf('automationsSchedulerCapacityDetail', {
      managed: formatCount(schedulerManaged()),
      legacy: formatCount(schedulerLegacy()),
      free: formatCount(schedulerFree()),
    });

  const storageWarning = () => summary()?.storage_warning === true;

  const storageWarningText = () =>
    tf('automationsStorageWarning', {
      free: formatBytes(summary()?.storage_free_bytes),
      total: formatBytes(summary()?.storage_total_bytes),
    });

  // Web Chat confirms drafts in another tab; refresh when it reports a change.
  createEffect(
    on(
      automationsRevision,
      () => {
        if (mounted) void refreshAll();
      },
      { defer: true },
    ),
  );

  const selectTab = (tab: SectionTab) => {
    if (tab === 'history') {
      setHistoryFocus((current) => ({ automationId: null, nonce: current.nonce + 1 }));
    }
    setActiveTab(tab);
    if (tab === 'tasks') void loadTasks();
  };

  const handleViewHistory = (automationId: string) => {
    setHistoryFocus((current) => ({ automationId, nonce: current.nonce + 1 }));
    setActiveTab('history');
  };

  const applyFilter = (filter: TaskStateFilter) => {
    setStateFilter((current) => (current === filter && filter !== 'all' ? 'all' : filter));
    setActiveTab('tasks');
    void loadTasks();
  };

  const statValue = (value: number | undefined) => (value === undefined ? '—' : formatCount(value));

  const nextValue = () => {
    const nextMs = summary()?.next_ms ?? 0;
    return nextMs > 0 ? formatDateTimeMs(nextMs, false) : '—';
  };

  const stale = () => (tasksError() !== null || summaryError() !== null) && tasks().length > 0;

  createEffect(on(() => props.active, (active) => {
    if (!active) return;
    void refreshAll({ initial: tasks().length === 0 }).then(() => schedulePoll());
    const onVisibility = () => {
      if (document.hidden) return;
      void refreshAll();
      schedulePoll();
    };
    document.addEventListener('visibilitychange', onVisibility);
    onCleanup(() => {
      document.removeEventListener('visibilitychange', onVisibility);
      if (pollTimer !== null) window.clearTimeout(pollTimer);
    });
  }));

  onCleanup(() => {
    mounted = false;
    if (pollTimer !== null) window.clearTimeout(pollTimer);
  });

  return (
    <div class="flex flex-col gap-4">
      <TabShell>
        <PageHeader
          title={t('automationsTitle') as string}
          description={t('automationsDescription') as string}
          actions={
            <Button
              variant="primary"
              size="sm"
              onClick={() => {
                setActiveTab('tasks');
                setCreateNonce((value) => value + 1);
              }}
            >
              <Plus class="h-4 w-4" />
              {t('automationsNew')}
            </Button>
          }
        />

        <div class="flex flex-wrap items-center gap-x-3 gap-y-1 border-b border-[var(--color-border-subtle)] px-4 py-2 text-[0.72rem]">
          <span class="font-medium text-[var(--color-text-secondary)]">{schedulerCapacityText()}</span>
          <span class="text-[var(--color-text-muted)]">{schedulerCapacityDetail()}</span>
          <Show when={stale()}>
            <span class="ml-auto text-[var(--color-orange)]">{t('automationsStaleData')}</span>
          </Show>
        </div>

        <Show when={storageWarning() || schedulerFull() || schedulerNear()}>
          <div class="flex flex-col gap-2 border-b border-[var(--color-border-subtle)] px-4 py-3">
            <Show when={storageWarning()}>
              <Banner kind="warning" message={storageWarningText()} />
            </Show>
            <Show when={schedulerFull()}>
              <Banner
                kind="warning"
                message={tf('automationsSchedulerFull', {
                  used: formatCount(schedulerUsed()),
                  max: formatCount(schedulerMax()),
                })}
              />
            </Show>
            <Show when={schedulerNear()}>
              <Banner
                kind="warning"
                message={tf('automationsSchedulerNear', {
                  free: formatCount(schedulerFree()),
                  max: formatCount(schedulerMax()),
                })}
              />
            </Show>
          </div>
        </Show>

        <div class="border-b border-[var(--color-border-subtle)] p-4">
          <div class="automation-kpis grid grid-cols-2 gap-2 sm:grid-cols-3 xl:grid-cols-7">
            <StatCard
              label={t('automationsStatTotal') as string}
              value={statValue(summary()?.total)}
              hint={t('automationsStatTotalHint') as string}
              onClick={() => applyFilter('all')}
              active={stateFilter() === 'all' && activeTab() === 'tasks'}
            />
            <StatCard
              label={t('automationsStatScheduled') as string}
              value={statValue(summary()?.scheduled ?? summary()?.active)}
              tone={(summary()?.scheduled ?? 0) > 0 ? 'good' : 'neutral'}
              hint={t('automationsStatScheduledHint') as string}
              onClick={() => applyFilter('scheduled')}
              active={stateFilter() === 'scheduled' && activeTab() === 'tasks'}
            />
            <StatCard
              label={t('automationsStatRunning') as string}
              value={statValue(summary()?.running)}
              tone={(summary()?.running ?? 0) > 0 ? 'warn' : 'neutral'}
              hint={t('automationsStatRunningHint') as string}
              onClick={() => applyFilter('running')}
              active={stateFilter() === 'running' && activeTab() === 'tasks'}
            />
            <StatCard
              label={t('automationsStatQueued') as string}
              value={statValue(summary()?.queued ?? summary()?.queue_depth)}
              tone={(summary()?.queued ?? 0) > 0 ? 'warn' : 'neutral'}
              hint={t('automationsStatQueuedHint') as string}
              onClick={() => applyFilter('queued')}
              active={stateFilter() === 'queued' && activeTab() === 'tasks'}
            />
            <div class={kpiExpanded() ? 'contents' : 'hidden sm:contents'}>
            <StatCard
              label={t('automationsStatPaused') as string}
              value={statValue(summary()?.paused)}
              tone={(summary()?.paused ?? 0) > 0 ? 'warn' : 'neutral'}
              hint={t('automationsStatPausedHint') as string}
              onClick={() => applyFilter('paused')}
              active={stateFilter() === 'paused' && activeTab() === 'tasks'}
              />
              <StatCard
              label={t('automationsStatFailed') as string}
              value={statValue(summary()?.failed)}
              tone={(summary()?.failed ?? 0) > 0 ? 'bad' : 'neutral'}
              hint={t('automationsStatFailedHint') as string}
              onClick={() => applyFilter('failed')}
              active={stateFilter() === 'failed' && activeTab() === 'tasks'}
              />
              <StatCard
              label={t('automationsStatNext') as string}
              value={nextValue()}
              hint={t('automationsStatNextHint') as string}
              />
            </div>
          </div>
          <button
            type="button"
            class="mt-2 inline-flex w-full items-center justify-center rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] px-2 py-1.5 text-[0.72rem] text-[var(--color-text-secondary)] hover:bg-white/[0.03] sm:hidden"
            aria-expanded={kpiExpanded()}
            onClick={() => setKpiExpanded(!kpiExpanded())}
          >
            {kpiExpanded() ? (t('automationsStatShowLess') as string) : (t('automationsStatShowMore') as string)}
          </button>
          <Show when={summaryError()}>
            <p
              class="m-0 mt-2 truncate text-[0.72rem] text-[var(--color-danger)]"
              title={summaryError() ?? undefined}
            >
              {t('automationsSummaryError')}
            </p>
          </Show>
        </div>

        <div class="flex flex-nowrap gap-1 overflow-x-auto border-b border-[var(--color-border-subtle)] px-3">
          <For each={TABS}>
            {(tab) => (
              <button
                type="button"
                class={[
                  '-mb-px inline-flex shrink-0 items-center gap-2 whitespace-nowrap border-b-2 px-3 py-2.5 text-[0.82rem] font-medium transition',
                  activeTab() === tab.id
                    ? 'border-[var(--color-accent)] text-[var(--color-text-primary)]'
                    : 'border-transparent text-[var(--color-text-secondary)] hover:text-[var(--color-text-primary)]',
                ].join(' ')}
                aria-current={activeTab() === tab.id ? 'page' : undefined}
                onClick={() => selectTab(tab.id)}
              >
                {t(tab.labelKey)}
                <Show when={tab.id === 'tasks' && tasks().length > 0}>
                  <span class="rounded-full bg-white/[0.06] px-1.5 py-0.5 text-[0.66rem] tabular-nums text-[var(--color-text-muted)]">
                    {tasks().length}
                  </span>
                </Show>
              </button>
            )}
          </For>
        </div>

        <Show when={activeTab() === 'tasks'}>
          <AutomationTasksTab
            items={tasks()}
            loading={tasksLoading()}
            error={tasks().length === 0 ? tasksError() : null}
            runtime={runtime()}
            stateFilter={stateFilter()}
            onStateFilterChange={setStateFilter}
            createNonce={createNonce()}
            onReload={() => void loadTasks()}
            onChanged={handleChanged}
            onViewHistory={handleViewHistory}
          />
        </Show>
        <Show when={activeTab() === 'history'}>
          <AutomationHistoryTab automations={tasks()} focus={historyFocus()} />
        </Show>
        <Show when={activeTab() === 'settings'}>
          <AutomationSettingsTab summary={summary()} />
        </Show>
      </TabShell>
    </div>
  );
};
