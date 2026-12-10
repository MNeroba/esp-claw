import { createEffect, createSignal, For, onCleanup, onMount, Show, type Component } from 'solid-js';
import { createStore } from 'solid-js/store';
import { fetchFileContent, saveFileContent } from '../api/client';
import { TabShell } from '../components/layout/TabShell';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { CollapsibleConfigBlock, StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { SelectInput, TextArea } from '../components/ui/FormField';
import { PageHeader } from '../components/ui/PageHeader';
import { SavePanel } from '../components/ui/SavePanel';
import { t } from '../i18n';
import { createConfigTab } from '../state/configTab';
import { parseBoolean } from '../utils/bool';
import { requestConfirm } from '../state/confirm';
import { markDirty } from '../state/dirty';
import { pushToast } from '../state/toast';
import { mutationErrorText } from '../utils/mutation';

const FILES = {
  user: '/memory/user.md',
  identity: '/memory/identity.md',
  soul: '/memory/soul.md',
  longTerm: '/memory/memory.md',
} as const;
type MemoryPath = (typeof FILES)[keyof typeof FILES];
const paths = Object.values(FILES);
const recentMessageOptions = ['6', '12', '20'];
const contextBudgetOptions = ['0', '4096', '8192', '16384', '32768', '65536', '131072'];
const summaryBudgetOptions = ['128', '256', '512', '768', '1024'];

type MemoryFile = {
  loaded: boolean;
  exists: boolean;
  baseline: string;
  current: string;
  error: string | null;
};

const emptyFile = (): MemoryFile => ({
  loaded: false, exists: false, baseline: '', current: '', error: null,
});

type MemoryForm = {
  memory_mode: string;
  recent_messages: string;
  context_target_tokens: string;
  auto_compaction: string;
  summary_budget: string;
  session_retention_days: string;
};

export const MemoryPage: Component = () => {
  const tab = createConfigTab<MemoryForm>({
    tab: 'memory',
    trackDirty: false,
    groups: ['memory', 'im'],
    toForm: (config) => ({
      memory_mode: config.memory_mode || 'smart',
      recent_messages: config.recent_messages || '12',
      context_target_tokens: config.context_target_tokens || '16384',
      auto_compaction: parseBoolean(config.auto_compaction, true) ? 'true' : 'false',
      summary_budget: config.summary_budget || '1024',
      session_retention_days: config.session_retention_days || '0',
    }),
    fromForm: (form) => ({ ...form }),
  });
  const [files, setFiles] = createStore<Record<MemoryPath, MemoryFile>>({
    [FILES.user]: emptyFile(),
    [FILES.identity]: emptyFile(),
    [FILES.soul]: emptyFile(),
    [FILES.longTerm]: emptyFile(),
  });
  const [refreshing, setRefreshing] = createSignal(false);
  const [savingFiles, setSavingFiles] = createSignal(false);
  let disposed = false;

  const fileDirty = (path: MemoryPath) => files[path].current !== files[path].baseline;
  const dirty = () => tab.dirty() || paths.some(fileDirty);
  createEffect(() => markDirty('memory', dirty()));
  onCleanup(() => {
    disposed = true;
    markDirty('memory', false);
  });

  // One read at a time keeps the device heap bounded. Each request may replace
  // only the text approved for refresh, even if the user edits another file meanwhile.
  const refresh = async (selected: MemoryPath[]) => {
    if (refreshing() || savingFiles()) return;
    if (selected.some(fileDirty) && !(await requestConfirm({
      title: t('unsavedTitle'),
      message: t('unsavedRefreshBody'),
      confirmLabel: t('unsavedDiscard'),
      cancelLabel: t('unsavedStay'),
      tone: 'danger',
    }))) return;
    if (disposed || refreshing() || savingFiles()) return;
    const snapshots = selected.map((path) => ({ path, text: files[path].current }));
    setRefreshing(true);
    try {
      for (const { path, text } of snapshots) {
        try {
          const { content, missing } = await fetchFileContent(path, { allowMissing: true });
          if (disposed) return;
          setFiles(path, {
            loaded: true,
            exists: !missing,
            baseline: content,
            current: files[path].current === text ? content : files[path].current,
            error: null,
          });
        } catch (error) {
          if (disposed) return;
          setFiles(path, 'error', (error as Error).message);
        }
      }
    } finally {
      setRefreshing(false);
    }
  };

  onMount(() => { void refresh(paths); });

  const save = async () => {
    if (refreshing() || savingFiles() || tab.saving()) return;
    const snapshots = paths.filter(fileDirty).map((path) => ({ path, text: files[path].current }));
    setSavingFiles(true);
    try {
      // Settings and files use independent APIs. Successful writes advance only
      // their own baseline; failed writes and edits made during a save stay dirty.
      if (tab.dirty()) await tab.save().catch(() => undefined); // tab displays its error
      let wroteFile = false;
      for (const { path, text } of snapshots) {
        if (disposed) return;
        try {
          await saveFileContent(path, text);
          if (disposed) return;
          setFiles(path, { baseline: text, exists: true, error: null });
          wroteFile = true;
        } catch (error) {
          if (disposed) return;
          const message = mutationErrorText(error, t('memorySaveError') as string);
          setFiles(path, 'error', message);
          pushToast(message, 'error');
        }
      }
      if (wroteFile) pushToast(t('fileEditorSaved'), 'success');
    } finally {
      setSavingFiles(false);
    }
  };

  const discard = () => {
    tab.discard();
    for (const path of paths) setFiles(path, 'current', files[path].baseline);
  };

  const FileEditor: Component<{ path: MemoryPath }> = (props) => {
    const file = () => files[props.path];
    const readOnly = props.path === FILES.longTerm;
    return (
      <div class="grid gap-2 pt-3">
        <Show when={file().error}>
          {(error) => <Banner kind="error" message={error()} />}
        </Show>
        <div class="flex flex-wrap items-center justify-between gap-2">
          <code class="text-xs text-[var(--color-text-secondary)]">{props.path}</code>
          <Button size="xs" onClick={() => void refresh([props.path])} disabled={refreshing() || savingFiles()}>
            {t('memoryRefresh')}
          </Button>
        </div>
        <Show when={file().loaded}>
          <Show when={file().exists || !readOnly} fallback={<p class="m-0 text-sm text-[var(--color-text-muted)]">{t('memoryMissing')}</p>}>
            <TextArea
              aria-label={props.path}
              data-testid={`memory-editor-${props.path}`}
              readonly={readOnly}
              value={file().current}
              onInput={(event) => {
                if (!readOnly) setFiles(props.path, 'current', event.currentTarget.value);
              }}
            />
          </Show>
        </Show>
      </div>
    );
  };

  return (
    <TabShell>
      <PageHeader
        title={t('memoryTitle')}
        actions={
          <Button size="sm" onClick={() => void refresh(paths)} disabled={refreshing() || savingFiles()}>
            {t('memoryRefreshAll')}
          </Button>
        }
      />
      <Show when={tab.error()}>
        {(error) => <div class="px-5 pt-4"><Banner kind="error" message={error()} /></div>}
      </Show>
      <div class="divide-y divide-[var(--color-border-subtle)]">
        <CollapsibleConfigBlock title={t('memoryCardUserInfo')}>
          <FileEditor path={FILES.user} />
        </CollapsibleConfigBlock>
        <CollapsibleConfigBlock title={t('memoryIdentitySoul')} defaultOpen={false}>
          <FileEditor path={FILES.identity} />
          <FileEditor path={FILES.soul} />
        </CollapsibleConfigBlock>
        <CollapsibleConfigBlock title={t('memoryCardLongTerm')}>
          <div class="max-w-md pt-3">
            <SelectInput
              label={t('memoryMode')}
              hint={t('memoryModeHint')}
              value={tab.form.memory_mode}
              onChange={(event) => tab.setForm('memory_mode', event.currentTarget.value)}
            >
              <option value="off">{t('memoryModeOff')}</option>
              <option value="manual">{t('memoryModeManual')}</option>
              <option value="smart">{t('memoryModeSmart')}</option>
            </SelectInput>
          </div>
          <FileEditor path={FILES.longTerm} />
        </CollapsibleConfigBlock>
        <StaticConfigBlock title={t('memoryContextManagement')}>
          <div class="max-w-md pt-3">
            <SelectInput
              label={t('memoryRecentMessages')}
              hint={t('memoryRecentMessagesHint')}
              value={tab.form.recent_messages}
              onChange={(event) => tab.setForm('recent_messages', event.currentTarget.value)}
            >
              <Show when={!recentMessageOptions.includes(tab.form.recent_messages)}>
                <option value={tab.form.recent_messages}>{tab.form.recent_messages}</option>
              </Show>
              <For each={recentMessageOptions}>{(n) => <option value={n}>{n}</option>}</For>
            </SelectInput>
          </div>
          <div class="max-w-xl pt-3">
            <SelectInput
              label={t('memoryContextBudget')}
              hint={t('memoryContextBudgetHint')}
              value={tab.form.context_target_tokens}
              onChange={(event) => tab.setForm('context_target_tokens', event.currentTarget.value)}
            >
              <Show when={!contextBudgetOptions.includes(tab.form.context_target_tokens)}>
                <option value={tab.form.context_target_tokens}>{tab.form.context_target_tokens}</option>
              </Show>
              <For each={contextBudgetOptions}>
                {(n) => <option value={n}>{n === '0' ? t('memoryContextBudgetOff') : n}</option>}
              </For>
            </SelectInput>
          </div>
          <div class="grid gap-3 max-w-xl pt-3">
            <SelectInput
              label={t('memoryAutoCompaction')}
              hint={t('memoryAutoCompactionHint')}
              value={tab.form.auto_compaction}
              onChange={(event) => tab.setForm('auto_compaction', event.currentTarget.value)}
            >
              <option value="true">{t('memoryAutoCompactionOn')}</option>
              <option value="false">{t('memoryAutoCompactionOff')}</option>
            </SelectInput>
            <SelectInput
              label={t('memorySummaryBudget')}
              hint={t('memorySummaryBudgetHint')}
              value={tab.form.summary_budget}
              onChange={(event) => tab.setForm('summary_budget', event.currentTarget.value)}
            >
              <Show when={!summaryBudgetOptions.includes(tab.form.summary_budget)}>
                <option value={tab.form.summary_budget}>{tab.form.summary_budget}</option>
              </Show>
              <For each={summaryBudgetOptions}>{(n) => <option value={n}>{n}</option>}</For>
            </SelectInput>
          </div>
        </StaticConfigBlock>
        <StaticConfigBlock title={t('memorySessionManagement')}>
          <div class="max-w-xl pt-3">
            <SelectInput
              label={t('sessionRetention')}
              hint={t('sessionRetentionHint')}
              value={tab.form.session_retention_days}
              onChange={(event) => tab.setForm('session_retention_days', event.currentTarget.value)}
            >
              <option value="0">{t('sessionRetentionNever')}</option>
              <For each={['7', '14', '30', '90']}>
                {(days) => <option value={days}>{days} {t('sessionRetentionDays')}</option>}
              </For>
            </SelectInput>
          </div>
        </StaticConfigBlock>
      </div>
      <SavePanel
        dirty={dirty()}
        loading={tab.loading() || refreshing()}
        saving={savingFiles() || tab.saving()}
        restartRequired={tab.restartRequired()}
        onSave={() => void save()}
        onDiscard={discard}
      />
    </TabShell>
  );
};
