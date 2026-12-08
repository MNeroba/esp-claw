import { createEffect, createSignal, For, onCleanup, Show, type Component } from 'solid-js';
import { createStore } from 'solid-js/store';
import { t } from '../i18n';
import { fetchFileContent, fetchFileList, saveFileContent, type FileEntry } from '../api/client';
import { SelectInput } from '../components/ui/FormField';
import { appConfig, ensureConfigGroups, saveConfig } from '../state/config';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { CollapsibleConfigBlock } from '../components/ui/ConfigBlocks';
import { Button } from '../components/ui/Button';
import { Banner } from '../components/ui/Banner';
import { markDirty } from '../state/dirty';
import { Switch } from '../components/ui/Switch';
import { requestConfirm } from '../state/confirm';
import { pushToast } from '../state/toast';

type MemoryFile = {
  path: string;
  titleKey: 'memoryCardLongTerm' | 'memoryCardSoul' | 'memoryCardIdentity' | 'memoryCardUserInfo';
  editable: boolean;
};

const MEMORY_FILES: MemoryFile[] = [
  { path: '/memory/memory.md', titleKey: 'memoryCardLongTerm', editable: false },
  { path: '/memory/soul.md', titleKey: 'memoryCardSoul', editable: true },
  { path: '/memory/identity.md', titleKey: 'memoryCardIdentity', editable: true },
  { path: '/memory/user.md', titleKey: 'memoryCardUserInfo', editable: true },
];

type MemoryStateItem = {
  exists: boolean;
  baseline: string;
  current: string;
  loading: boolean;
  saving: boolean;
  error: string | null;
};

function initialState(): Record<string, MemoryStateItem> {
  const out: Record<string, MemoryStateItem> = {};
  for (const file of MEMORY_FILES) {
    out[file.path] = {
      exists: false,
      baseline: '',
      current: '',
      loading: false,
      saving: false,
      error: null,
    };
  }
  return out;
}

export const MemoryPage: Component = () => {
  const [state, setState] = createStore<Record<string, MemoryStateItem>>(initialState());
  const [globalError, setGlobalError] = createSignal<string | null>(null);
  const [refreshing, setRefreshing] = createSignal(false);
  const [initialized, setInitialized] = createSignal(false);
  const [memoryMode, setMemoryMode] = createSignal('smart');
  const [autoCompaction, setAutoCompaction] = createSignal(true);
  const [contextTarget, setContextTarget] = createSignal('16384');
  const [recentMessages, setRecentMessages] = createSignal('12');
  const [summaryBudget, setSummaryBudget] = createSignal('1024');

  /** Every HTTP load/save for a path gets a token. A response may only update
   *  the editor while it is still the newest operation for that path. */
  const opSeq = new Map<string, number>();
  let listSeq = 0;
  let disposed = false;

  const nextOp = (path: string) => {
    const next = (opSeq.get(path) ?? 0) + 1;
    opSeq.set(path, next);
    return next;
  };
  const currentOp = (path: string) => opSeq.get(path) ?? 0;
  const invalidateOps = () => {
    for (const file of MEMORY_FILES) nextOp(file.path);
  };

  const isDirty = () =>
    MEMORY_FILES.some((file) => state[file.path]!.current !== state[file.path]!.baseline);

  createEffect(() => {
    markDirty('memory', isDirty());
  });

  createEffect(() => {
    const configured = appConfig().memory_mode;
    if (configured === 'off' || configured === 'manual' || configured === 'smart') {
      setMemoryMode(configured);
    }
    setAutoCompaction(appConfig().auto_compaction !== 'false');
    setContextTarget(appConfig().context_target_tokens || '16384');
    setRecentMessages(appConfig().recent_messages || '12');
    setSummaryBudget(appConfig().summary_budget || '1024');
  });

  const saveContext = async (values: Record<string, string>) => {
    try {
      await ensureConfigGroups(['memory']);
      await saveConfig(values);
      pushToast(t('memoryContextSaved') as string, 'success', 2500);
    } catch (e) {
      setGlobalError((e as Error).message);
    }
  };

  const changeMemoryMode = async (value: string) => {
    setMemoryMode(value);
    try {
      await ensureConfigGroups(['memory']);
      await saveConfig({ memory_mode: value });
      pushToast(t('memoryModeSaved') as string, 'success', 2500);
    } catch (e) {
      setGlobalError((e as Error).message);
    }
  };

  onCleanup(() => {
    disposed = true;
    markDirty('memory', false);
  });

  const confirmDiscard = async () => {
    if (!isDirty()) return true;
    return requestConfirm({
      title: t('unsavedTitle') as string,
      message: t('unsavedRefreshBody') as string,
      confirmLabel: t('unsavedDiscard') as string,
      cancelLabel: t('unsavedStay') as string,
      tone: 'danger',
    });
  };

  /** The user explicitly approved discarding local edits. Keep the text visible
   *  but make the current value the new baseline; edits typed after this point
   *  are distinguishable because current diverges from baseline again. */
  const discardAllBuffers = () => {
    for (const file of MEMORY_FILES) {
      if (state[file.path]!.current !== state[file.path]!.baseline) {
        setState(file.path, 'baseline', state[file.path]!.current);
      }
    }
  };

  const loadAll = async () => {
    if (!(await confirmDiscard())) return;
    // Confirmed discard: the old dirty state must not block the refresh, but
    // operations already in flight must not overwrite the new snapshot.
    discardAllBuffers();
    invalidateOps();
    const seq = ++listSeq;
    setGlobalError(null);
    setRefreshing(true);
    try {
      let entries: FileEntry[] = [];
      try {
        const dir = await fetchFileList('/memory');
        entries = dir.entries ?? [];
      } catch (err) {
        if (String((err as Error).message || '').includes('404')) {
          entries = [];
        } else {
          throw err;
        }
      }
      if (disposed || seq !== listSeq) return;
      const names = new Set(entries.map((entry) => entry.name));
      for (const file of MEMORY_FILES) {
        if (disposed || seq !== listSeq) return;
        const fileName = file.path.split('/').pop()!;
        const op = nextOp(file.path);
        if (!names.has(fileName)) {
          // Missing-file branch has the same guard as a present file: never
          // erase text the user typed while the directory listing was in flight.
          if (state[file.path]!.current !== state[file.path]!.baseline) continue;
          if (op !== currentOp(file.path)) continue;
          setState(file.path, {
            exists: false,
            baseline: '',
            current: '',
            error: null,
          });
          continue;
        }
        const { content } = await fetchFileContent(file.path);
        if (disposed || seq !== listSeq || op !== currentOp(file.path)) continue;
        // Edits made after the confirmation (while this request was running)
        // win over the response and remain dirty.
        if (state[file.path]!.current !== state[file.path]!.baseline) continue;
        setState(file.path, {
          exists: true,
          baseline: content,
          current: content,
          error: null,
        });
      }
      if (!disposed && seq === listSeq) setInitialized(true);
    } catch (err) {
      if (!disposed && seq === listSeq) setGlobalError((err as Error).message);
    } finally {
      if (!disposed && seq === listSeq) setRefreshing(false);
    }
  };

  const refreshOne = async (path: string) => {
    if (state[path]!.current !== state[path]!.baseline) {
      const ok = await requestConfirm({
        title: t('unsavedTitle') as string,
        message: t('unsavedRefreshBody') as string,
        confirmLabel: t('unsavedDiscard') as string,
        cancelLabel: t('unsavedStay') as string,
        tone: 'danger',
      });
      if (!ok) return;
      // Explicit discard: clear the dirty baseline before fetching, otherwise
      // the in-flight guard would refuse the very refresh the user approved.
      setState(path, 'baseline', state[path]!.current);
    }
    const op = nextOp(path);
    setState(path, 'loading', true);
    setState(path, 'error', null);
    try {
      const { content, missing } = await fetchFileContent(path, { allowMissing: true });
      if (disposed || op !== currentOp(path)) return;
      // A new local edit during the request stays dirty and is not replaced.
      if (state[path]!.current !== state[path]!.baseline) return;
      if (missing) {
        setState(path, {
          exists: false,
          baseline: '',
          current: '',
          loading: false,
          error: null,
        });
      } else {
        setState(path, {
          exists: true,
          baseline: content,
          current: content,
          loading: false,
          error: null,
        });
      }
    } catch (err) {
      if (disposed || op !== currentOp(path)) return;
      setState(path, 'error', (err as Error).message);
    } finally {
      if (!disposed && op === currentOp(path)) setState(path, 'loading', false);
    }
  };

  const saveOne = async (path: string) => {
    const op = nextOp(path);
    // Send exactly the snapshot the user saw. Edits typed while the request is
    // in flight are not part of this save and must remain dirty.
    const snapshot = state[path]!.current;
    setState(path, 'saving', true);
    setState(path, 'error', null);
    try {
      await saveFileContent(path, snapshot);
      if (disposed || op !== currentOp(path)) return;
      setState(path, 'baseline', snapshot);
      setState(path, 'exists', true);
      pushToast(t('fileEditorSaved') as string, 'success');
    } catch (err) {
      if (disposed || op !== currentOp(path)) return;
      setState(path, 'error', (err as Error).message);
      pushToast((err as Error).message, 'error');
    } finally {
      if (!disposed && op === currentOp(path)) setState(path, 'saving', false);
    }
  };

  const discardOne = (path: string) => {
    nextOp(path);
    setState(path, 'current', state[path]!.baseline);
  };

  createEffect(() => {
    if (!initialized()) {
      void loadAll();
    }
  });

  return (
    <TabShell>
      <PageHeader
        title={t('memoryTitle') as string}
        description={t('memoryDescription') as string}
        actions={
          <Button size="sm" variant="secondary" onClick={() => void loadAll()} disabled={refreshing()}>
            {t('memoryRefreshAll')}
          </Button>
        }
      />
      <Show when={globalError()}>
        <div class="px-5 pt-4">
          <Banner kind="error" message={globalError() ?? undefined} />
        </div>
      </Show>
      <section class="px-5 py-4">
        <div class="max-w-md">
          <SelectInput
            label={t('memoryMode') as string}
            value={memoryMode()}
            onChange={(event) => void changeMemoryMode(event.currentTarget.value)}
          >
            <option value="off">{t('memoryModeOff') as string}</option>
            <option value="manual">{t('memoryModeManual') as string}</option>
            <option value="smart">{t('memoryModeSmart') as string}</option>
          </SelectInput>
          <p class="m-0 mt-2 text-xs leading-relaxed text-[var(--color-text-muted)]">
            {t('memoryModeHint') as string}
          </p>
        </div>
      
        <div class="mt-4 border-t border-[var(--color-border-subtle)] pt-4">
          <Switch
            checked={autoCompaction()}
            onChange={(checked) => {
              setAutoCompaction(checked);
              void saveContext({ auto_compaction: checked ? 'true' : 'false' });
            }}
            label={t('memoryAutoCompaction') as string}
            hint={t('memoryAutoCompactionHint') as string}
          />
          <div class="mt-3 grid gap-3 sm:grid-cols-3">
            <SelectInput label={t('memoryContextTarget') as string} value={contextTarget()}
              onChange={(event) => { setContextTarget(event.currentTarget.value); void saveContext({ context_target_tokens: event.currentTarget.value }); }}>
              <option value="8192">8192</option><option value="16384">16384</option><option value="32768">32768</option>
            </SelectInput>
            <SelectInput label={t('memoryRecentMessages') as string} value={recentMessages()}
              onChange={(event) => { setRecentMessages(event.currentTarget.value); void saveContext({ recent_messages: event.currentTarget.value }); }}>
              <option value="6">6</option><option value="12">12</option><option value="20">20</option>
            </SelectInput>
            <SelectInput label={t('memorySummaryBudget') as string} value={summaryBudget()}
              onChange={(event) => { setSummaryBudget(event.currentTarget.value); void saveContext({ summary_budget: event.currentTarget.value }); }}>
              <option value="512">512</option><option value="1024">1024</option><option value="2048">2048</option>
            </SelectInput>
          </div>
        </div>
      </section>
      <div class="divide-y divide-[var(--color-border-subtle)] mt-2">
        <For each={MEMORY_FILES}>
          {(file) => {
            const data = () => state[file.path]!;
            const dirty = () => data().current !== data().baseline;
            return (
              <CollapsibleConfigBlock
                title={t(file.titleKey) as string}
                defaultOpen
                headerEnd={
                  <Button
                    size="sm"
                    variant="secondary"
                    onClick={() => void refreshOne(file.path)}
                    disabled={data().loading || data().saving}
                  >
                    {t('memoryRefresh')}
                  </Button>
                }
              >
                <div class="flex flex-col gap-3 pt-2">
                  <Show when={data().error}>
                    <Banner kind="error" message={data().error ?? undefined} />
                  </Show>
                  <Show
                    when={data().exists || file.editable}
                    fallback={
                      <div class="rounded-[var(--radius-sm)] border border-dashed border-[var(--color-border-subtle)] bg-white/[0.02] p-3 text-[0.82rem] text-[var(--color-text-muted)]">
                        {file.titleKey === 'memoryCardLongTerm'
                          ? t('memoryMissing')
                          : t('memoryAuxMissing')}
                      </div>
                    }
                  >
                    <textarea
                      data-testid={`memory-editor-${file.path}`}
                      spellcheck={false}
                      readonly={!file.editable}
                      class={[
                        'w-full min-h-[220px] rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] p-3 text-[0.88rem] leading-6 font-mono text-[var(--color-text-primary)] focus:outline-none focus:border-[rgba(232,54,45,0.4)]',
                        file.titleKey === 'memoryCardLongTerm' ? 'min-h-[300px]' : '',
                      ].join(' ')}
                      value={data().current}
                      onInput={(event) => {
                        if (!file.editable) return;
                        setState(file.path, 'current', event.currentTarget.value);
                      }}
                    />
                  </Show>
                  <Show when={file.editable}>
                    <div class="flex flex-wrap items-center justify-end gap-2">
                      <Show when={dirty()}>
                        <span class="text-[0.78rem] text-[var(--color-orange)] font-medium mr-auto sm:mr-0">
                          ●&nbsp;{t('unsavedIndicator')}
                        </span>
                      </Show>
                      <Button
                        size="sm"
                        variant="secondary"
                        disabled={!dirty() || data().saving || data().loading}
                        data-testid={`memory-discard-${file.path}`}
                        onClick={() => discardOne(file.path)}
                      >
                        {t('discardBtn')}
                      </Button>
                      <Button
                        size="sm"
                        variant="primary"
                        disabled={!dirty() || data().saving || data().loading}
                        data-testid={`memory-save-${file.path}`}
                        onClick={() => void saveOne(file.path)}
                      >
                        {data().saving ? '…' : t('fileEditorSave')}
                      </Button>
                    </div>
                  </Show>
                </div>
              </CollapsibleConfigBlock>
            );
          }}
        </For>
      </div>
    </TabShell>
  );
};
