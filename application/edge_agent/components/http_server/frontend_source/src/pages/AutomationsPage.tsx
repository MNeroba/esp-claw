import { createSignal, For, onCleanup, onMount, Show, type Component } from 'solid-js';

import {
  fetchAutomations,
  fetchAutomationSummary,
  type AutomationItem,
  type AutomationSummary,
} from '../api/client';
import { t, type TKey } from '../i18n';
import { formatCount } from '../utils/format';
import { automationErrorText, formatDateTimeMs } from '../utils/automations';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { AutomationHistoryTab } from '../components/automations/AutomationHistoryTab';
import { AutomationSettingsTab } from '../components/automations/AutomationSettingsTab';
import { AutomationTasksTab } from '../components/automations/AutomationTasksTab';
import { StatCard } from '../components/automations/shared';

const SUMMARY_POLL_MS = 10_000;
const TASK_LIMIT = 100;

type SectionTab = 'tasks' | 'history' | 'settings';

type TabDefinition = { id: SectionTab; labelKey: TKey };

const TABS: TabDefinition[] = [
  { id: 'tasks', labelKey: 'automationsTabTasks' },
  { id: 'history', labelKey: 'automationsTabHistory' },
  { id: 'settings', labelKey: 'automationsTabSettings' },
];

type HistoryFocus = { automationId: string | null; nonce: number };

export const AutomationsPage: Component = () => {
  const [activeTab, setActiveTab] = createSignal<SectionTab>('tasks');
  const [summary, setSummary] = createSignal<AutomationSummary | null>(null);
  const [summaryError, setSummaryError] = createSignal<string | null>(null);
  const [tasks, setTasks] = createSignal<AutomationItem[]>([]);
  const [tasksLoading, setTasksLoading] = createSignal(true);
  const [tasksError, setTasksError] = createSignal<string | null>(null);
  const [historyFocus, setHistoryFocus] = createSignal<HistoryFocus>({
    automationId: null,
    nonce: 0,
  });
  let summaryBusy = false;
  let tasksSeq = 0;
  let mounted = true;

  const loadSummary = async () => {
    if (summaryBusy) return;
    summaryBusy = true;
    try {
      const response = await fetchAutomationSummary();
      if (!mounted) return;
      setSummary(response);
      setSummaryError(null);
    } catch (error) {
      if (!mounted) return;
      setSummaryError(automationErrorText(error, t('automationsRequestFailed') as string));
    } finally {
      summaryBusy = false;
    }
  };

  const loadTasks = async () => {
    const seq = ++tasksSeq;
    setTasksLoading(true);
    setTasksError(null);
    try {
      const response = await fetchAutomations({ offset: 0, limit: TASK_LIMIT });
      if (seq !== tasksSeq || !mounted) return;
      setTasks(Array.isArray(response.items) ? response.items : []);
    } catch (error) {
      if (seq !== tasksSeq || !mounted) return;
      setTasksError(automationErrorText(error, t('automationsRequestFailed') as string));
    } finally {
      if (seq === tasksSeq && mounted) setTasksLoading(false);
    }
  };

  const refreshAll = () => {
    void loadSummary();
    void loadTasks();
  };

  const handleChanged = () => {
    refreshAll();
  };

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

  const statValue = (value: number | undefined) => (value === undefined ? '—' : formatCount(value));

  const nextValue = () => {
    const nextMs = summary()?.next_ms ?? 0;
    return nextMs > 0 ? formatDateTimeMs(nextMs, false) : '—';
  };

  onMount(() => {
    refreshAll();
    const timer = window.setInterval(() => {
      if (!document.hidden) void loadSummary();
    }, SUMMARY_POLL_MS);
    onCleanup(() => window.clearInterval(timer));
  });

  onCleanup(() => {
    mounted = false;
  });

  return (
    <div class="flex flex-col gap-4">
      <TabShell>
        <PageHeader
          title={t('automationsTitle') as string}
          description={t('automationsDescription') as string}
        />

        <div class="border-b border-[var(--color-border-subtle)] p-4">
          <div class="grid grid-cols-2 gap-2 sm:grid-cols-3 xl:grid-cols-6">
            <StatCard
              label={t('automationsStatTotal') as string}
              value={statValue(summary()?.total)}
            />
            <StatCard
              label={t('automationsStatActive') as string}
              value={statValue(summary()?.enabled)}
              tone={(summary()?.enabled ?? 0) > 0 ? 'good' : 'neutral'}
            />
            <StatCard
              label={t('automationsStatRunning') as string}
              value={statValue(summary()?.running)}
              tone={(summary()?.running ?? 0) > 0 ? 'warn' : 'neutral'}
            />
            <StatCard
              label={t('automationsStatPaused') as string}
              value={statValue(summary()?.paused)}
              tone={(summary()?.paused ?? 0) > 0 ? 'warn' : 'neutral'}
            />
            <StatCard
              label={t('automationsStatFailed') as string}
              value={statValue(summary()?.failed)}
              tone={(summary()?.failed ?? 0) > 0 ? 'bad' : 'neutral'}
            />
            <StatCard label={t('automationsStatNext') as string} value={nextValue()} />
          </div>
          <Show when={summaryError()}>
            <p
              class="m-0 mt-2 truncate text-[0.72rem] text-[var(--color-danger)]"
              title={summaryError() ?? undefined}
            >
              {t('automationsSummaryError')}
            </p>
          </Show>
        </div>

        <div class="flex flex-wrap gap-1 border-b border-[var(--color-border-subtle)] px-3">
          <For each={TABS}>
            {(tab) => (
              <button
                type="button"
                class={[
                  '-mb-px inline-flex items-center gap-2 border-b-2 px-3 py-2.5 text-[0.82rem] font-medium transition',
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
            error={tasksError()}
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
