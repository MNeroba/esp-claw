import {
  ArrowUpDown,
  Ban,
  CircleCheck,
  CirclePlay,
  Clock,
  Copy,
  Ellipsis,
  LoaderCircle,
  Pause,
  Pencil,
  Play,
  Plus,
  RefreshCw,
  Search,
  Square,
  Trash2,
} from 'lucide-solid';
import {
  createEffect,
  createMemo,
  createSignal,
  For,
  onCleanup,
  Show,
  type Component,
  type JSX,
} from 'solid-js';
import { Portal } from 'solid-js/web';

import {
  deleteAutomation,
  fetchAutomation,
  runAutomationAction,
  type AutomationAction,
  type AutomationDetail,
  type AutomationItem,
  type AutomationType,
  type AutomationWorkerRuntime,
} from '../../api/client';
import { t, tf } from '../../i18n';
import {
  AUTOMATION_PLACEHOLDER,
  automationActionErrorText,
  automationErrorText,
  automationTypeLabel,
  deliveryChannelLabel,
  formatDateTimeMs,
  formatSchedule,
  notifyPolicyLabel,
  taskExecution,
  taskMatchesState,
  type TaskStateFilter,
} from '../../utils/automations';
import { formatCount, formatDuration } from '../../utils/format';
import { markDirty } from '../../state/dirty';
import { pushToast } from '../../state/toast';
import { Banner } from '../ui/Banner';
import { Button } from '../ui/Button';
import { Modal } from '../ui/Modal';
import { AutomationEditorModal, type AutomationEditorMode } from './AutomationEditorModal';
import {
  DeliveryBadge,
  EmptyState,
  ExecutionStateBadge,
  InlineMeta,
  TaskExecutionBadge,
  TaskStateBadge,
} from './shared';

type TasksTabProps = {
  items: AutomationItem[];
  loading: boolean;
  error: string | null;
  runtime?: AutomationWorkerRuntime | null;
  stateFilter?: TaskStateFilter;
  onStateFilterChange?: (filter: TaskStateFilter) => void;
  onReload: () => void;
  onChanged: () => void;
  onViewHistory: (id: string) => void;
};

type EditorState = {
  open: boolean;
  mode: AutomationEditorMode;
  loading: boolean;
  detail: AutomationDetail | null;
};

type SortKey = 'name' | 'next' | 'state';
type TypeFilter = 'all' | AutomationType;

const TYPE_FILTERS: TypeFilter[] = [
  'all',
  'reminder',
  'agent_task',
  'monitoring',
  'capability_task',
];
const STATE_FILTERS: TaskStateFilter[] = [
  'all',
  'active',
  'scheduled',
  'running',
  'queued',
  'paused',
  'failed',
  'disabled',
  'completed',
];

const EMPTY_EDITOR: EditorState = {
  open: false,
  mode: 'create',
  loading: false,
  detail: null,
};

const STATE_RANK: Record<string, number> = {
  running: 0,
  queued: 1,
  failed: 2,
  timeout: 3,
  cancelled: 4,
  skipped: 5,
  scheduled: 6,
  success: 7,
  no_changes: 8,
  interrupted: 9,
  disabled: 10,
};

const MenuItem: Component<{
  label: string;
  icon: JSX.Element;
  onClick: () => void;
  danger?: boolean;
  disabled?: boolean;
}> = (props) => (
  <button
    type="button"
    role="menuitem"
    disabled={props.disabled}
    class={[
      'flex w-full items-center gap-2 px-3 py-1.5 text-left text-[0.78rem] transition disabled:cursor-not-allowed disabled:opacity-50',
      props.danger
        ? 'text-[var(--color-danger)] hover:bg-[rgba(248,113,113,0.08)]'
        : 'text-[var(--color-text-secondary)] hover:bg-white/[0.05] hover:text-[var(--color-text-primary)]',
    ].join(' ')}
    onClick={(event) => {
      event.stopPropagation();
      props.onClick();
    }}
  >
    <span class="inline-flex h-3.5 w-3.5 shrink-0 items-center justify-center [&>svg]:h-3.5 [&>svg]:w-3.5">
      {props.icon}
    </span>
    <span class="truncate">{props.label}</span>
  </button>
);

function typeFilterLabel(filter: TypeFilter): string {
  if (filter === 'all') return t('automationsFilterAllTypes') as string;
  return automationTypeLabel(filter);
}

function stateFilterLabel(filter: TaskStateFilter): string {
  switch (filter) {
    case 'all':
      return t('automationsFilterAllStates') as string;
    case 'active':
      return t('automationsFilterActive') as string;
    case 'scheduled':
      return t('automationsStatusScheduled') as string;
    case 'running':
      return t('automationsStatusRunning') as string;
    case 'queued':
      return t('automationsHistoryStateQueued') as string;
    case 'paused':
      return t('automationsStatusPaused') as string;
    case 'failed':
      return t('automationsStatusError') as string;
    case 'disabled':
      return t('automationsStatusDisabled') as string;
    case 'completed':
      return t('automationsStatusCompleted') as string;
    default:
      return filter;
  }
}

export const AutomationTasksTab: Component<TasksTabProps> = (props) => {
  const [search, setSearch] = createSignal('');
  const [typeFilter, setTypeFilter] = createSignal<TypeFilter>('all');
  const [localStateFilter, setLocalStateFilter] = createSignal<TaskStateFilter>('all');
  const [sortKey, setSortKey] = createSignal<SortKey>('next');
  const stateFilter = () => props.stateFilter ?? localStateFilter();
  const setStateFilter = (filter: TaskStateFilter) => {
    if (props.onStateFilterChange) props.onStateFilterChange(filter);
    else setLocalStateFilter(filter);
  };
  const [sortAsc, setSortAsc] = createSignal(true);
  const [menuOpen, setMenuOpen] = createSignal<string | null>(null);
  const [menuPosition, setMenuPosition] = createSignal({ left: 0, top: 0 });
  const [menuItem, setMenuItem] = createSignal<AutomationItem | null>(null);
  const [busyId, setBusyId] = createSignal<string | null>(null);
  const [editor, setEditor] = createSignal<EditorState>(EMPTY_EDITOR);
  const [pendingDelete, setPendingDelete] = createSignal<AutomationItem | null>(null);
  const [deleting, setDeleting] = createSignal(false);
  let editorSeq = 0;

  createEffect(() => {
    markDirty('automations', editor().open);
  });
  onCleanup(() => markDirty('automations', false));

  createEffect(() => {
    if (!menuOpen()) return;
    const close = (event: PointerEvent) => {
      const target = event.target as HTMLElement | null;
      if (target?.closest('[data-automation-menu]')) return;
      setMenuOpen(null);
    };
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setMenuOpen(null);
    };
    const closeOnViewportChange = () => setMenuOpen(null);
    document.addEventListener('pointerdown', close);
    document.addEventListener('keydown', onKeyDown);
    window.addEventListener('resize', closeOnViewportChange);
    window.addEventListener('scroll', closeOnViewportChange, true);
    onCleanup(() => {
      document.removeEventListener('pointerdown', close);
      document.removeEventListener('keydown', onKeyDown);
      window.removeEventListener('resize', closeOnViewportChange);
      window.removeEventListener('scroll', closeOnViewportChange, true);
    });
  });

  createEffect(() => {
    if (menuOpen()) return;
    setMenuItem(null);
  });

  const filtered = createMemo(() => {
    const keyword = search().trim().toLowerCase();
    const type = typeFilter();
    const state = stateFilter();
    const list = props.items.filter((item) => {
      if (type !== 'all' && item.type !== type) return false;
      if (!taskMatchesState(item, state, props.runtime)) return false;
      if (!keyword) return true;
      return [item.name, item.description, item.capability, item.id]
        .join(' ')
        .toLowerCase()
        .includes(keyword);
    });
    const direction = sortAsc() ? 1 : -1;
    return list.sort((a, b) => {
      let result = 0;
      if (sortKey() === 'name') {
        result = a.name.localeCompare(b.name);
      } else if (sortKey() === 'state') {
        const execA = taskExecution(a, props.runtime).state;
        const execB = taskExecution(b, props.runtime).state;
        result =
          (STATE_RANK[execA] ?? 99) - (STATE_RANK[execB] ?? 99) ||
          a.name.localeCompare(b.name);
      } else {
        const nextA = (a.next_ms ?? 0) > 0 ? (a.next_ms ?? 0) : Number.MAX_SAFE_INTEGER;
        const nextB = (b.next_ms ?? 0) > 0 ? (b.next_ms ?? 0) : Number.MAX_SAFE_INTEGER;
        result = nextA - nextB || a.name.localeCompare(b.name);
      }
      return result * direction;
    });
  });

  const hasActiveFilters = () =>
    search().trim() !== '' || typeFilter() !== 'all' || stateFilter() !== 'all';

  const clearFilters = () => {
    setSearch('');
    setTypeFilter('all');
    setStateFilter('all');
  };

  const closeEditor = () => {
    editorSeq++;
    setEditor(EMPTY_EDITOR);
  };

  const openCreateEditor = () => {
    editorSeq++;
    setMenuOpen(null);
    setEditor({ open: true, mode: 'create', loading: false, detail: null });
  };

  const openEditorFor = async (item: AutomationItem, mode: 'edit' | 'duplicate') => {
    const seq = ++editorSeq;
    setMenuOpen(null);
    setEditor({ open: true, mode, loading: true, detail: null });
    try {
      const detail = await fetchAutomation(item.id);
      if (seq !== editorSeq) return;
      setEditor({ open: true, mode, loading: false, detail });
    } catch (error) {
      if (seq !== editorSeq) return;
      closeEditor();
      pushToast(automationErrorText(error, t('automationsRequestFailed') as string), 'error', 5500);
    }
  };

  const applyAction = async (item: AutomationItem, action: AutomationAction) => {
    setMenuOpen(null);
    setBusyId(item.id);
    try {
      const response = await runAutomationAction(action, { id: item.id });
      if (action === 'run') {
        pushToast(
          tf('automationsRunQueued', {
            id: response.execution_id ?? item.id,
          }),
          'success',
          4200,
        );
      } else {
        pushToast(t('automationsActionDone') as string, 'success');
      }
      props.onChanged();
    } catch (error) {
      pushToast(
        tf('automationsActionFailed', {
          error: automationActionErrorText(
            error,
            action === 'run' ? 'run' : 'other',
            t('automationsRequestFailed') as string,
          ),
        }),
        'error',
        5500,
      );
    } finally {
      setBusyId(null);
    }
  };

  const confirmDelete = async () => {
    const item = pendingDelete();
    if (!item) return;
    setDeleting(true);
    try {
      await deleteAutomation(item.id);
      pushToast(t('automationsDeleted') as string, 'success');
      setPendingDelete(null);
      props.onChanged();
    } catch (error) {
      pushToast(
        tf('automationsActionFailed', {
          error: automationErrorText(error, t('automationsRequestFailed') as string),
        }),
        'error',
        5500,
      );
    } finally {
      setDeleting(false);
    }
  };

  const executionIdOf = (item: AutomationItem): string | null => {
    const active = props.runtime?.active;
    if (active?.automation_id === item.id) return active.exec_id;
    const queued = props.runtime?.queue?.find((entry) => entry.automation_id === item.id);
    return queued?.exec_id ?? null;
  };

  const stopExecution = async (item: AutomationItem) => {
    const executionId = executionIdOf(item);
    if (!executionId || busyId() === item.id) return;
    setBusyId(item.id);
    try {
      await runAutomationAction('cancel', { execution_id: executionId });
      pushToast(t('automationsActionDone') as string, 'success');
      props.onChanged();
    } catch (error) {
      pushToast(
        tf('automationsActionFailed', {
          error: automationActionErrorText(
            error,
            'cancel',
            t('automationsRequestFailed') as string,
          ),
        }),
        'error',
        5500,
      );
    } finally {
      setBusyId(null);
    }
  };

  const renderLastResult = (item: AutomationItem) => {
    const exec = item.last_execution;
    return (
      <Show
        when={exec}
        fallback={
          <span class="text-[0.78rem] text-[var(--color-text-muted)]">
            {t('automationsNever')}
          </span>
        }
      >
        <span class="block text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
          {formatDateTimeMs(exec!.finished_ms || exec!.started_ms, false)}
        </span>
        <span class="mt-1 inline-flex flex-wrap gap-1">
          <ExecutionStateBadge state={exec!.state} short />
        </span>
        <Show when={exec!.duration_ms > 0}>
          <InlineMeta>{formatDuration(exec!.duration_ms)}</InlineMeta>
        </Show>
      </Show>
    );
  };

  const openRowMenu = (item: AutomationItem, event: MouseEvent) => {
    const button = event.currentTarget as HTMLElement | null;
    const rect = button?.getBoundingClientRect();
    const width = 208;
    const estimatedHeight = 270;
    const margin = 8;
    let left = rect ? rect.right - width : margin;
    let top = rect ? rect.bottom + 4 : margin;
    if (typeof window !== 'undefined') {
      left = Math.max(margin, Math.min(left, window.innerWidth - width - margin));
      if (top + estimatedHeight > window.innerHeight - margin) {
        top = Math.max(margin, (rect?.top ?? margin) - estimatedHeight - 4);
      }
    }
    setMenuPosition({ left, top });
    setMenuItem(item);
    setMenuOpen(menuOpen() === item.id ? null : item.id);
  };

  const renderActions = (item: AutomationItem) => (
    <div class="relative inline-flex items-center justify-end gap-0.5" data-automation-menu>
      <Show
        when={taskExecution(item, props.runtime).active}
        fallback={
          <Button
            variant="ghost"
            size="xs"
            aria-label={t('automationsRunNow') as string}
            title={t('automationsRunNow') as string}
            disabled={busyId() === item.id}
            onClick={(event) => {
              event.stopPropagation();
              void applyAction(item, 'run');
            }}
          >
            <Play class="h-3.5 w-3.5" />
          </Button>
        }
      >
        <Button
          variant="danger-ghost"
          size="xs"
          aria-label={t('automationsStop') as string}
          title={t('automationsStop') as string}
          disabled={busyId() === item.id}
          onClick={(event) => {
            event.stopPropagation();
            void stopExecution(item);
          }}
        >
          <Square class="h-3.5 w-3.5" />
        </Button>
      </Show>
      <Button
        variant="ghost"
        size="xs"
        aria-haspopup="menu"
        aria-expanded={menuOpen() === item.id}
        aria-label={tf('automationsActionsFor', { name: item.name })}
        disabled={busyId() === item.id}
        onClick={(event) => {
          event.stopPropagation();
          openRowMenu(item, event);
        }}
      >
        <Show when={busyId() === item.id} fallback={<Ellipsis class="h-4 w-4" />}>
          <LoaderCircle class="h-4 w-4 animate-spin" />
        </Show>
      </Button>
    </div>
  );

  return (
    <div class="tasks-viewport flex min-w-0 flex-col">
      <div class="flex flex-col gap-3 border-b border-[var(--color-border-subtle)] p-4">
        <div class="flex flex-col gap-2 sm:flex-row sm:items-center">
          <div class="relative min-w-0 flex-1">
            <Search class="pointer-events-none absolute left-3 top-1/2 h-4 w-4 -translate-y-1/2 text-[var(--color-text-muted)]" />
            <input
              type="search"
              class="w-full pl-9"
              placeholder={t('automationsSearchPlaceholder') as string}
              value={search()}
              onInput={(event) => setSearch(event.currentTarget.value)}
            />
          </div>
          <div class="flex shrink-0 flex-wrap gap-2">
            <Button variant="primary" onClick={openCreateEditor}>
              <Plus class="h-4 w-4" />
              {t('automationsNew')}
            </Button>
            <Button variant="secondary" onClick={props.onReload} disabled={props.loading}>
              <RefreshCw class={props.loading ? 'h-4 w-4 animate-spin' : 'h-4 w-4'} />
              {t('automationsRefresh')}
            </Button>
          </div>
        </div>
        <div class="flex flex-wrap items-center gap-2">
          <label class="inline-flex items-center gap-1.5 text-[0.72rem] text-[var(--color-text-muted)]">
            {t('automationsFilterType')}
            <select
              class="w-auto min-w-[8.5rem] py-1.5 text-[0.78rem]"
              value={typeFilter()}
              onChange={(event) => setTypeFilter(event.currentTarget.value as TypeFilter)}
            >
              <For each={TYPE_FILTERS}>
                {(filter) => <option value={filter}>{typeFilterLabel(filter)}</option>}
              </For>
            </select>
          </label>
          <label class="inline-flex items-center gap-1.5 text-[0.72rem] text-[var(--color-text-muted)]">
            {t('automationsFilterState')}
            <select
              class="w-auto min-w-[8rem] py-1.5 text-[0.78rem]"
              value={stateFilter()}
              onChange={(event) => setStateFilter(event.currentTarget.value as TaskStateFilter)}
            >
              <For each={STATE_FILTERS}>
                {(filter) => <option value={filter}>{stateFilterLabel(filter)}</option>}
              </For>
            </select>
          </label>
          <label class="inline-flex items-center gap-1.5 text-[0.72rem] text-[var(--color-text-muted)]">
            {t('automationsSortBy')}
            <select
              class="w-auto min-w-[7.5rem] py-1.5 text-[0.78rem]"
              value={sortKey()}
              onChange={(event) => setSortKey(event.currentTarget.value as SortKey)}
            >
              <option value="name">{t('automationsSortName')}</option>
              <option value="next">{t('automationsSortNext')}</option>
              <option value="state">{t('automationsSortState')}</option>
            </select>
          </label>
          <Button
            variant="ghost"
            size="xs"
            title={
              sortAsc() ? (t('automationsSortAsc') as string) : (t('automationsSortDesc') as string)
            }
            onClick={() => setSortAsc(!sortAsc())}
          >
            <ArrowUpDown class="h-3.5 w-3.5" />
            {sortAsc() ? t('automationsSortAsc') : t('automationsSortDesc')}
          </Button>
          <Show when={hasActiveFilters()}>
            <Button variant="ghost" size="xs" onClick={clearFilters}>
              {t('automationsClearFilters')}
            </Button>
          </Show>
          <span class="ml-auto text-[0.72rem] text-[var(--color-text-muted)]">
            {tf('automationsTaskCount', { count: filtered().length, total: props.items.length })}
          </span>
        </div>
      </div>

      <Show when={props.error}>
        <div class="min-w-0 p-4">
          <Banner kind="error" message={props.error ?? undefined} />
        </div>
      </Show>

      <div class="min-w-0 p-4">
        <Show
          when={props.items.length > 0}
          fallback={
            <Show
              when={!props.loading}
              fallback={
                <div class="flex items-center justify-center gap-2 py-12 text-[0.85rem] text-[var(--color-text-muted)]">
                  <LoaderCircle class="h-4 w-4 animate-spin" />
                  {t('automationsLoading')}
                </div>
              }
            >
              <Show
                when={props.error}
                fallback={<EmptyState>{t('automationsNoTasks')}</EmptyState>}
              >
                <EmptyState>{t('automationsTasksLoadFailed')}</EmptyState>
              </Show>
            </Show>
          }
        >
          <Show
            when={filtered().length > 0}
            fallback={<EmptyState>{t('automationsNoMatch')}</EmptyState>}
          >
            {/* Desktop table */}
            <div class="tasks-table min-w-0 overflow-x-auto rounded-[var(--radius-md)] border border-[var(--color-border-subtle)]">
              <table class="w-full min-w-[820px] table-fixed border-collapse text-left">
                <thead>
                  <tr class="bg-[var(--color-bg-card)]">
                    <th class="w-[24%] px-3 py-2.5 text-[0.7rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsColName')}
                    </th>
                    <th class="w-[10%] px-3 py-2.5 text-[0.7rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsColType')}
                    </th>
                    <th class="w-[16%] px-3 py-2.5 text-[0.7rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsColSchedule')}
                    </th>
                    <th class="w-[12%] px-3 py-2.5 text-[0.7rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsColState')}
                    </th>
                    <th class="w-[10%] px-2 py-2.5 text-[0.7rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsColNext')}
                    </th>
                    <th class="w-[11%] px-3 py-2.5 text-[0.7rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsColLast')}
                    </th>
                    <th class="w-[12%] px-3 py-2.5 text-[0.7rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                      {t('automationsColDelivery')}
                    </th>
                    <th class="w-[5%] px-2 py-2.5 text-right">
                      <span class="sr-only">{t('automationsColActions')}</span>
                    </th>
                  </tr>
                </thead>
                <tbody>
                  <For each={filtered()}>
                    {(item) => (
                      <tr class="border-t border-[var(--color-border-subtle)] align-top transition hover:bg-white/[0.02]">
                        <td class="max-w-0 px-3 py-2.5">
                          <button
                            type="button"
                            class="block max-w-full truncate text-left text-[0.86rem] font-semibold text-[var(--color-text-primary)] hover:text-[var(--color-accent-soft)]"
                            title={item.name}
                            onClick={() => void openEditorFor(item, 'edit')}
                          >
                            {item.name}
                          </button>
                          <Show when={item.description}>
                            <InlineMeta>{item.description}</InlineMeta>
                          </Show>
                          <InlineMeta class="font-mono text-[0.66rem]">{item.id}</InlineMeta>
                        </td>
                        <td class="px-3 py-2.5 text-[0.8rem] text-[var(--color-text-secondary)]">
                          {automationTypeLabel(item.type)}
                          <Show
                            when={
                              item.capability &&
                              (item.type === 'monitoring' || item.type === 'capability_task')
                            }
                          >
                            <InlineMeta class="font-mono">{item.capability}</InlineMeta>
                          </Show>
                        </td>
                        <td class="px-3 py-2.5 text-[0.76rem] leading-snug text-[var(--color-text-secondary)]">
                          <span class="break-words">{formatSchedule(item.schedule)}</span>
                        </td>
                        <td class="px-3 py-2.5">
                          <div class="flex flex-col items-start gap-1">
                            <TaskStateBadge item={item} />
                            <Show when={taskExecution(item, props.runtime).active}>
                              <TaskExecutionBadge item={item} runtime={props.runtime} />
                            </Show>
                          </div>
                        </td>
                        <td class="px-3 py-2.5 text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
                          <Show
                            when={(item.next_ms ?? 0) > 0}
                            fallback={
                              <span class="text-[var(--color-text-muted)]">
                                {t('automationsNoNextRun')}
                              </span>
                            }
                          >
                            {formatDateTimeMs(item.next_ms, false)}
                          </Show>
                        </td>
                        <td class="px-3 py-2.5">{renderLastResult(item)}</td>
                        <td class="px-3 py-2.5 text-[0.8rem] text-[var(--color-text-secondary)]">
                          <Show
                            when={item.last_execution?.delivery}
                            fallback={
                              <span class="text-[var(--color-text-muted)]">
                                {t('automationsNever')}
                              </span>
                            }
                          >
                            <DeliveryBadge state={item.last_execution!.delivery} />
                          </Show>
                          <InlineMeta>
                            {deliveryChannelLabel(item.delivery.channel)} ·{' '}
                            {notifyPolicyLabel(item.delivery.policy)}
                          </InlineMeta>
                        </td>
                        <td class="px-2 py-2.5 text-right">{renderActions(item)}</td>
                      </tr>
                    )}
                  </For>
                </tbody>
              </table>
            </div>

            {/* Mobile cards */}
            <div class="tasks-cards flex-col gap-2">
              <For each={filtered()}>
                {(item) => (
                  <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] p-3">
                    <div class="flex items-start justify-between gap-2">
                      <button
                        type="button"
                        class="min-w-0 flex-1 truncate text-left text-[0.9rem] font-semibold text-[var(--color-text-primary)]"
                        onClick={() => void openEditorFor(item, 'edit')}
                      >
                        {item.name}
                      </button>
                      <span class="flex shrink-0 flex-col items-end gap-1">
                        <TaskStateBadge item={item} />
                        <Show when={taskExecution(item, props.runtime).active}>
                          <TaskExecutionBadge item={item} runtime={props.runtime} />
                        </Show>
                      </span>
                    </div>
                    <Show when={item.description}>
                      <p class="m-0 mt-1 line-clamp-2 text-[0.76rem] text-[var(--color-text-muted)]">
                        {item.description}
                      </p>
                    </Show>
                    <div class="mt-2 grid grid-cols-2 gap-x-3 gap-y-1.5">
                      <div class="min-w-0">
                        <div class="text-[0.66rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsColType')}
                        </div>
                        <div class="truncate text-[0.78rem] text-[var(--color-text-secondary)]">
                          {automationTypeLabel(item.type)}
                        </div>
                      </div>
                      <div class="min-w-0">
                        <div class="text-[0.66rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsColSchedule')}
                        </div>
                        <div
                          class="truncate text-[0.78rem] text-[var(--color-text-secondary)]"
                          title={formatSchedule(item.schedule)}
                        >
                          {formatSchedule(item.schedule)}
                        </div>
                      </div>
                      <div class="min-w-0">
                        <div class="text-[0.66rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsColNext')}
                        </div>
                        <div class="truncate text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
                          {(item.next_ms ?? 0) > 0
                            ? formatDateTimeMs(item.next_ms, false)
                            : t('automationsNoNextRun')}
                        </div>
                      </div>
                      <div class="min-w-0">
                        <div class="text-[0.66rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsColLast')}
                        </div>
                        <Show
                          when={item.last_execution}
                          fallback={
                            <div class="text-[0.78rem] text-[var(--color-text-muted)]">
                              {t('automationsNever')}
                            </div>
                          }
                        >
                          <div class="truncate text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
                            {formatDateTimeMs(
                              item.last_execution!.finished_ms ||
                                item.last_execution!.started_ms,
                              false,
                            )}
                          </div>
                          <div class="mt-1 flex flex-wrap gap-1">
                            <ExecutionStateBadge state={item.last_execution!.state} short />
                          </div>
                        </Show>
                      </div>
                      <div class="min-w-0">
                        <div class="text-[0.66rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsColDelivery')}
                        </div>
                        <Show
                          when={item.last_execution?.delivery}
                          fallback={
                            <div class="text-[0.78rem] text-[var(--color-text-muted)]">
                              {t('automationsNever')}
                            </div>
                          }
                        >
                          <DeliveryBadge state={item.last_execution!.delivery} />
                          <InlineMeta>{deliveryChannelLabel(item.delivery.channel)}</InlineMeta>
                        </Show>
                      </div>
                      <div class="min-w-0">
                        <div class="text-[0.66rem] uppercase tracking-wide text-[var(--color-text-muted)]">
                          {t('automationsHistoryColDuration')}
                        </div>
                        <div class="text-[0.78rem] text-[var(--color-text-secondary)] tabular-nums">
                          {item.last_execution && item.last_execution.duration_ms > 0
                            ? formatDuration(item.last_execution.duration_ms)
                            : t('automationsNever')}
                        </div>
                      </div>
                    </div>
                    <div class="mt-2 flex items-center justify-between gap-2 border-t border-[var(--color-border-subtle)] pt-2">
                      <span class="truncate font-mono text-[0.66rem] text-[var(--color-text-muted)]">
                        {item.id}
                      </span>
                      {renderActions(item)}
                    </div>
                  </div>
                )}
              </For>
            </div>
          </Show>
        </Show>
      </div>

      <Portal>
        <Show when={menuItem()}>
          {(item) => (
            <div
              role="menu"
              data-automation-menu
              class="fixed z-[900] w-52 overflow-hidden rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] py-1 shadow-[0_16px_40px_rgba(0,0,0,0.5)]"
              style={{
                left: `${menuPosition().left}px`,
                top: `${menuPosition().top}px`,
              }}
              onClick={(event) => event.stopPropagation()}
            >
              <MenuItem
                label={t('automationsEdit') as string}
                icon={<Pencil />}
                disabled={busyId() === item().id}
                onClick={() => void openEditorFor(item(), 'edit')}
              />
              <MenuItem
                label={
                  item().paused
                    ? (t('automationsResume') as string)
                    : (t('automationsPause') as string)
                }
                icon={item().paused ? <CirclePlay /> : <Pause />}
                disabled={busyId() === item().id}
                onClick={() => void applyAction(item(), item().paused ? 'resume' : 'pause')}
              />
              <MenuItem
                label={
                  item().enabled
                    ? (t('automationsDisable') as string)
                    : (t('automationsEnable') as string)
                }
                icon={item().enabled ? <Ban /> : <CircleCheck />}
                disabled={busyId() === item().id}
                onClick={() => void applyAction(item(), item().enabled ? 'disable' : 'enable')}
              />
              <MenuItem
                label={t('automationsDuplicate') as string}
                icon={<Copy />}
                disabled={busyId() === item().id}
                onClick={() => void openEditorFor(item(), 'duplicate')}
              />
              <MenuItem
                label={t('automationsViewHistory') as string}
                icon={<Clock />}
                disabled={busyId() === item().id}
                onClick={() => {
                  setMenuOpen(null);
                  props.onViewHistory(item().id);
                }}
              />
              <div class="my-1 h-px bg-[var(--color-border-subtle)]" />
              <MenuItem
                danger
                label={t('automationsDelete') as string}
                icon={<Trash2 />}
                disabled={busyId() === item().id}
                onClick={() => {
                  setMenuOpen(null);
                  setPendingDelete(item());
                }}
              />
            </div>
          )}
        </Show>
      </Portal>

      <AutomationEditorModal
        open={editor().open}
        mode={editor().mode}
        loading={editor().loading}
        detail={editor().detail}
        onClose={closeEditor}
        onSaved={() => {
          closeEditor();
          props.onChanged();
        }}
      />

      <Modal
        open={pendingDelete() !== null}
        onClose={() => {
          if (!deleting()) setPendingDelete(null);
        }}
        title={t('automationsDeleteTitle') as string}
        widthClass="w-full max-w-md"
        actions={
          <>
            <Button variant="ghost" onClick={() => setPendingDelete(null)} disabled={deleting()}>
              {t('automationsCancel')}
            </Button>
            <Button variant="primary" onClick={() => void confirmDelete()} disabled={deleting()}>
              {deleting()
                ? (t('automationsDeleting') as string)
                : (t('automationsDeleteConfirm') as string)}
            </Button>
          </>
        }
      >
        <p class="m-0 p-5 text-[0.88rem] leading-relaxed text-[var(--color-text-secondary)]">
          {tf('automationsDeleteBody', { name: pendingDelete()?.name ?? AUTOMATION_PLACEHOLDER })}
        </p>
      </Modal>
    </div>
  );
};
