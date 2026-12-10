import { LoaderCircle, RefreshCw } from 'lucide-solid';
import {
  createEffect,
  createMemo,
  createSignal,
  For,
  on,
  onCleanup,
  onMount,
  Show,
  type Component,
} from 'solid-js';

import {
  fetchAutomationHistory,
  type AutomationExecution,
  type AutomationExecutionState,
  type AutomationItem,
} from '../../api/client';
import { t, tf } from '../../i18n';
import {
  automationErrorText,
  executionStateLabel,
  formatDateTimeMs,
  isActiveExecution,
  shortenId,
} from '../../utils/automations';
import { formatCount, formatDuration } from '../../utils/format';
import { Banner } from '../ui/Banner';
import { Button } from '../ui/Button';
import { AutomationExecutionDetailModal } from './AutomationExecutionDetailModal';
import {
  DeliveryBadge,
  EmptyState,
  ExecutionStateBadge,
  NotifiedBadge,
} from './shared';

const PAGE_SIZE = 20;
const HISTORY_POLL_MS = 5000;

type HistoryFocus = { automationId: string | null; nonce: number };

type HistoryTabProps = {
  automations: AutomationItem[];
  focus: HistoryFocus;
};

type StateFilter = 'all' | AutomationExecutionState;

type DetailState = {
  open: boolean;
  id: string | null;
  seed: AutomationExecution | null;
};

const EXECUTION_STATES: AutomationExecutionState[] = [
  'queued',
  'running',
  'success',
  'no_changes',
  'failed',
  'timeout',
  'cancelled',
  'skipped',
  'interrupted',
];

export const AutomationHistoryTab: Component<HistoryTabProps> = (props) => {
  const [filterId, setFilterId] = createSignal('all');
  const [stateFilter, setStateFilter] = createSignal<StateFilter>('all');
  const [items, setItems] = createSignal<AutomationExecution[]>([]);
  const [loading, setLoading] = createSignal(true);
  const [refreshing, setRefreshing] = createSignal(false);
  const [loadingMore, setLoadingMore] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);
  const [hasMore, setHasMore] = createSignal(false);
  const [detail, setDetail] = createSignal<DetailState>({ open: false, id: null, seed: null });
  let requestSeq = 0;
  let busy = false;

  const loadHistory = async (reset: boolean, quiet = false) => {
    if (!reset && (loadingMore() || loading() || refreshing() || !hasMore())) return;
    if (quiet && busy) return;
    const seq = ++requestSeq;
    busy = true;
    if (reset) {
      setError(null);
      if (quiet) setRefreshing(true);
      else setLoading(true);
    } else {
      setLoadingMore(true);
    }
    const selected = filterId();
    try {
      const limit = reset && quiet ? Math.min(100, Math.max(PAGE_SIZE, items().length)) : PAGE_SIZE;
      const response = await fetchAutomationHistory(
        selected === 'all' ? undefined : selected,
        reset ? 0 : items().length,
        limit,
      );
      if (seq !== requestSeq) return;
      const page = Array.isArray(response.items) ? response.items : [];
      if (reset && quiet) {
        // Merge a fresh head into the loaded pages instead of resetting the
        // list: pagination, scroll position and the open detail modal survive.
        const merged = [...page];
        const seen = new Set(page.map((execution) => execution.id));
        for (const execution of items()) {
          if (!seen.has(execution.id)) merged.push(execution);
        }
        setItems(merged);
        setHasMore(page.length === limit && (hasMore() || merged.length > page.length));
      } else {
        setItems(reset ? page : [...items(), ...page]);
        setHasMore(page.length === limit);
      }
    } catch (err) {
      if (seq !== requestSeq) return;
      setError(automationErrorText(err, t('automationsRequestFailed') as string));
      if (reset) {
        setItems([]);
        setHasMore(false);
      }
    } finally {
      if (seq === requestSeq) {
        busy = false;
        if (reset) {
          setLoading(false);
          setRefreshing(false);
        } else {
          setLoadingMore(false);
        }
      }
    }
  };

  onMount(() => {
    const focus = props.focus;
    if (focus.nonce > 0) setFilterId(focus.automationId ?? 'all');
    void loadHistory(true);
  });

  createEffect(
    on(
      () => props.focus.nonce,
      () => {
        if (props.focus.nonce === 0) return;
        setFilterId(props.focus.automationId ?? 'all');
        void loadHistory(true);
      },
      { defer: true },
    ),
  );

  const activeCount = createMemo(
    () => items().filter((execution) => isActiveExecution(execution.state)).length,
  );

  createEffect(() => {
    // Refresh the head even after several pages were loaded. This keeps new and
    // active executions current without discarding older history.
    const timer = window.setInterval(() => {
      if (!document.hidden) void loadHistory(true, true);
    }, activeCount() > 0 ? HISTORY_POLL_MS : HISTORY_POLL_MS * 2);
    onCleanup(() => window.clearInterval(timer));
  });

  const visible = createMemo(() => {
    const selected = stateFilter();
    if (selected === 'all') return items();
    return items().filter((execution) => execution.state === selected);
  });

  const changeFilter = (id: string) => {
    setFilterId(id);
    setHasMore(false);
    void loadHistory(true);
  };

  const openDetail = (execution: AutomationExecution) => {
    setDetail({ open: true, id: execution.id, seed: execution });
  };

  const closeDetail = () => {
    setDetail({ open: false, id: null, seed: null });
  };

  const renderScheduled = (execution: AutomationExecution) => (
    <>
      <span class="block text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
        {formatDateTimeMs(execution.scheduled_ms)}
      </span>
      <span class="block text-[0.68rem] text-[var(--color-text-muted)] tabular-nums">
        {execution.started_ms > 0
          ? tf('automationsHistoryStartedAt', { time: formatDateTimeMs(execution.started_ms) })
          : t('automationsHistoryNotStarted')}
      </span>
    </>
  );

  const renderAutomation = (execution: AutomationExecution) => (
    <>
      <span class="block truncate text-[0.8rem] font-medium text-[var(--color-text-primary)]">
        {execution.automation_name || execution.automation_id}
      </span>
      <span
        class="block truncate font-mono text-[0.66rem] text-[var(--color-text-muted)]"
        title={execution.id}
      >
        {shortenId(execution.id, 12, 5)}
      </span>
    </>
  );

  const renderTokens = (execution: AutomationExecution) =>
    `${formatCount(execution.prompt_tokens)} / ${formatCount(execution.completion_tokens)}`;

  return (
    <div class="flex flex-col">
      <div class="flex flex-col gap-3 border-b border-[var(--color-border-subtle)] p-4">
        <div class="flex flex-wrap items-end gap-2">
          <label class="inline-flex flex-col gap-1 text-[0.72rem] text-[var(--color-text-muted)]">
            {t('automationsHistoryAutomationFilter')}
            <select
              class="w-auto min-w-[11rem] py-1.5 text-[0.78rem]"
              value={filterId()}
              onChange={(event) => changeFilter(event.currentTarget.value)}
            >
              <option value="all">{t('automationsHistoryAllTasks')}</option>
              <For each={props.automations}>
                {(item) => <option value={item.id}>{item.name}</option>}
              </For>
            </select>
          </label>
          <label class="inline-flex flex-col gap-1 text-[0.72rem] text-[var(--color-text-muted)]">
            {t('automationsHistoryStateFilter')}
            <select
              class="w-auto min-w-[9rem] py-1.5 text-[0.78rem]"
              value={stateFilter()}
              onChange={(event) => setStateFilter(event.currentTarget.value as StateFilter)}
            >
              <option value="all">{t('automationsHistoryAllStates')}</option>
              <For each={EXECUTION_STATES}>
                {(state) => <option value={state}>{executionStateLabel(state)}</option>}
              </For>
            </select>
          </label>
          <div class="flex flex-wrap items-center gap-2">
            <Button
              variant="secondary"
              size="sm"
              onClick={() => void loadHistory(true)}
              disabled={loading() || refreshing()}
            >
              <RefreshCw
                class={loading() || refreshing() ? 'h-3.5 w-3.5 animate-spin' : 'h-3.5 w-3.5'}
              />
              {t('automationsRefresh')}
            </Button>
            <span class="text-[0.72rem] text-[var(--color-text-muted)]">
              {tf('automationsHistoryShown', { count: visible().length })}
            </span>
          </div>
        </div>
        <Show when={activeCount() > 0}>
          <Banner
            kind="info"
            message={tf('automationsHistoryRunningHint', { count: activeCount() })}
          />
        </Show>
      </div>

      <Show when={error() && items().length > 0}>
        <div class="px-4 pt-4">
          <Banner kind="error" message={error() ?? undefined} />
        </div>
      </Show>

      <div class="p-4">
        <Show
          when={items().length > 0}
          fallback={
            <Show
              when={!loading()}
              fallback={
                <div class="flex items-center justify-center gap-2 py-12 text-[0.85rem] text-[var(--color-text-muted)]">
                  <LoaderCircle class="h-4 w-4 animate-spin" />
                  {t('automationsLoading')}
                </div>
              }
            >
              <Show
                when={error()}
                fallback={<EmptyState>{t('automationsHistoryEmpty')}</EmptyState>}
              >
                <div class="flex flex-col items-center gap-2">
                  <p class="m-0 text-[0.82rem] text-[var(--color-text-muted)]">
                    {t('automationsHistoryLoadFailed')}
                  </p>
                  <Button variant="secondary" size="sm" onClick={() => void loadHistory(true)}>
                    {t('automationsRefresh')}
                  </Button>
                </div>
              </Show>
            </Show>
          }
        >
          <Show
            when={visible().length > 0}
            fallback={<EmptyState>{t('automationsHistoryEmptyFiltered')}</EmptyState>}
          >
            {/* Desktop table */}
            <div class="automation-history-table hidden overflow-x-auto rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] md:block">
              <table class="w-full min-w-[1080px] border-collapse text-left">
                <thead>
                  <tr class="bg-[var(--color-bg-card)]">
                    <th class="w-[11rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColScheduled')}
                    </th>
                    <th class="w-[6rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColDuration')}
                    </th>
                    <th class="w-[13rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColAutomation')}
                    </th>
                    <th class="w-[8rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColState')}
                    </th>
                    <th class="w-[5rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColIterations')}
                    </th>
                    <th class="w-[7rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColTokens')}
                    </th>
                    <th class="w-[5rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColTools')}
                    </th>
                    <th class="px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColSummary')}
                    </th>
                    <th class="w-[8rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColDelivery')}
                    </th>
                    <th class="w-[12rem] px-3 py-2.5 text-[0.68rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsHistoryColError')}
                    </th>
                  </tr>
                </thead>
                <tbody>
                  <For each={visible()}>
                    {(execution) => (
                      <tr
                        class="cursor-pointer border-t border-[var(--color-border-subtle)] align-top transition hover:bg-white/[0.02]"
                        tabindex={0}
                        onClick={() => openDetail(execution)}
                        onKeyDown={(event) => {
                          if (event.key === 'Enter' || event.key === ' ') {
                            event.preventDefault();
                            openDetail(execution);
                          }
                        }}
                      >
                        <td class="px-3 py-2.5">{renderScheduled(execution)}</td>
                        <td class="px-3 py-2.5 text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
                          {execution.duration_ms > 0 ? formatDuration(execution.duration_ms) : '—'}
                        </td>
                        <td class="px-3 py-2.5">{renderAutomation(execution)}</td>
                        <td class="px-3 py-2.5">
                          <ExecutionStateBadge state={execution.state} />
                        </td>
                        <td class="px-3 py-2.5 text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
                          {formatCount(execution.iterations)}
                        </td>
                        <td class="px-3 py-2.5 text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
                          {renderTokens(execution)}
                        </td>
                        <td class="px-3 py-2.5 text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
                          {formatCount(execution.tool_calls)}
                        </td>
                        <td class="px-3 py-2.5">
                          <span
                            class="block max-w-[16rem] truncate text-[0.78rem] text-[var(--color-text-secondary)]"
                            title={execution.summary}
                          >
                            {execution.summary || '—'}
                          </span>
                        </td>
                        <td class="px-3 py-2.5">
                          <div class="flex flex-wrap items-center gap-1.5">
                            <DeliveryBadge state={execution.delivery} />
                            <NotifiedBadge notified={execution.notified} />
                          </div>
                        </td>
                        <td class="px-3 py-2.5">
                          <span
                            class={[
                              'block max-w-[11rem] truncate text-[0.78rem]',
                              execution.error
                                ? 'text-[var(--color-danger)]'
                                : 'text-[var(--color-text-muted)]',
                            ].join(' ')}
                            title={execution.error}
                          >
                            {execution.error || '—'}
                          </span>
                        </td>
                      </tr>
                    )}
                  </For>
                </tbody>
              </table>
            </div>

            {/* Mobile cards */}
            <div class="automation-history-cards flex flex-col gap-2 md:hidden">
              <For each={visible()}>
                {(execution) => (
                  <button
                    type="button"
                    class="w-full rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] p-3 text-left transition hover:bg-white/[0.03]"
                    onClick={() => openDetail(execution)}
                  >
                    <div class="flex items-start justify-between gap-2">
                      <span class="min-w-0 flex-1 truncate text-[0.86rem] font-semibold text-[var(--color-text-primary)]">
                        {execution.automation_name || execution.automation_id}
                      </span>
                      <ExecutionStateBadge state={execution.state} />
                    </div>
                    <div class="mt-2 grid grid-cols-2 gap-x-3 gap-y-1.5">
                      <div>
                        <div class="text-[0.64rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsHistoryFieldScheduled')}
                        </div>
                        <div class="text-[0.75rem] text-[var(--color-text-secondary)] tabular-nums">
                          {formatDateTimeMs(execution.scheduled_ms)}
                        </div>
                      </div>
                      <div>
                        <div class="text-[0.64rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsHistoryFieldDuration')}
                        </div>
                        <div class="text-[0.75rem] text-[var(--color-text-secondary)] tabular-nums">
                          {execution.duration_ms > 0 ? formatDuration(execution.duration_ms) : '—'}
                        </div>
                      </div>
                      <div>
                        <div class="text-[0.64rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsHistoryFieldIterations')} /{' '}
                          {t('automationsHistoryColTools')}
                        </div>
                        <div class="text-[0.75rem] text-[var(--color-text-secondary)] tabular-nums">
                          {formatCount(execution.iterations)} / {formatCount(execution.tool_calls)}
                        </div>
                      </div>
                      <div>
                        <div class="text-[0.64rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsHistoryColTokens')}
                        </div>
                        <div class="text-[0.75rem] text-[var(--color-text-secondary)] tabular-nums">
                          {renderTokens(execution)}
                        </div>
                      </div>
                      <div class="col-span-2 min-w-0">
                        <div class="text-[0.64rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsHistoryFieldExecutionId')}
                        </div>
                        <div class="truncate font-mono text-[0.7rem] text-[var(--color-text-muted)]">
                          {execution.id}
                        </div>
                      </div>
                    </div>
                    <Show when={execution.summary}>
                      <p class="m-0 mt-2 line-clamp-2 text-[0.76rem] text-[var(--color-text-secondary)]">
                        {execution.summary}
                      </p>
                    </Show>
                    <Show when={execution.error}>
                      <p class="m-0 mt-2 line-clamp-2 text-[0.75rem] text-[var(--color-danger)]">
                        {execution.error}
                      </p>
                    </Show>
                    <div class="mt-2 flex items-center justify-between gap-2 border-t border-[var(--color-border-subtle)] pt-2 text-[0.72rem] text-[var(--color-text-muted)]">
                      <span class="flex flex-wrap items-center gap-1.5">
                        <DeliveryBadge state={execution.delivery} />
                        <NotifiedBadge notified={execution.notified} />
                      </span>
                      <span class="tabular-nums">{t('automationsHistoryOpenDetails')}</span>
                    </div>
                  </button>
                )}
              </For>
            </div>

            <Show when={hasMore()}>
              <div class="mt-3 flex justify-center">
                <Button
                  variant="secondary"
                  size="sm"
                  onClick={() => void loadHistory(false)}
                  disabled={loadingMore() || loading() || refreshing()}
                >
                  <Show when={loadingMore()}>
                    <LoaderCircle class="h-3.5 w-3.5 animate-spin" />
                  </Show>
                  {t('automationsHistoryLoadMore')}
                </Button>
              </div>
            </Show>
          </Show>
        </Show>
      </div>

      <AutomationExecutionDetailModal
        open={detail().open}
        executionId={detail().id}
        seed={detail().seed}
        onClose={closeDetail}
        onCancelled={() => void loadHistory(true, true)}
        onDeliveryRetried={() => void loadHistory(true, true)}
      />
    </div>
  );
};
