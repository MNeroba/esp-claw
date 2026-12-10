import { Copy, HardDriveDownload, Trash2, X } from 'lucide-solid';
import { createEffect, createSignal, For, onCleanup, Show, type Component } from 'solid-js';
import { Portal } from 'solid-js/web';
import { t, tf } from '../i18n';
import {
  createFolder,
  deletePath,
  downloadFolderTar,
  fetchFileContent,
  fileUrl,
  fetchFileList,
  fetchFileProblems,
  saveFileContent,
  uploadFile,
  type FileEntry,
} from '../api/client';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { Button } from '../components/ui/Button';
import { Banner } from '../components/ui/Banner';
import { Modal } from '../components/ui/Modal';
import { markDirty } from '../state/dirty';
import { requestConfirm } from '../state/confirm';
import { pushToast } from '../state/toast';
import { mutationErrorText } from '../utils/mutation';

const EDITABLE_EXT = ['.md', '.json', '.txt', '.jsonl', '.jsonc', '.lua', '.log'];

function parentOf(path: string): string {
  if (path === '/') return '/';
  const parts = path.split('/').filter(Boolean);
  parts.pop();
  return parts.length ? '/' + parts.join('/') : '/';
}

function joinPath(base: string, name: string): string {
  return base === '/' ? '/' + name : base + '/' + name;
}

function humanSize(bytes: number): string {
  if (bytes < 1024) return bytes + ' B';
  if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
  return (bytes / (1024 * 1024)).toFixed(1) + ' MB';
}

function isEditable(path: string): boolean {
  const lower = path.toLowerCase();
  return EDITABLE_EXT.some((ext) => lower.endsWith(ext));
}

function downloadHref(path: string): string {
  return fileUrl(path);
}

type EditorState = {
  open: boolean;
  path: string;
  content: string;
  baseline: string;
  loading: boolean;
  saving: boolean;
  error: string | null;
  readOnly: boolean;
};

type FolderDownloadState = {
  path: string;
  name: string;
  progress: number;
  controller: AbortController;
};

type FolderUploadItem = {
  file: File;
  relativePath: string;
};

// Match device path validation before issuing any writes.
function normalizeFolderPath(file: File): string | null {
  const path = file.webkitRelativePath;
  const parts = path.split('/');
  if (
    !path ||
    path.startsWith('/') ||
    path.includes('\\') ||
    path.includes('..') ||
    parts.length < 2 ||
    parts.some((part) => !part || part === '.')
  )
    return null;
  return parts.join('/');
}

function folderUploadDirectories(items: FolderUploadItem[], basePath: string): string[] {
  return [...new Set(items.map((item) => parentOf(joinPath(basePath, item.relativePath))))].sort(
    (a, b) => a.split('/').length - b.split('/').length,
  );
}

const initialEditor: EditorState = {
  open: false,
  path: '',
  content: '',
  baseline: '',
  loading: false,
  saving: false,
  error: null,
  readOnly: true,
};

export const FilesPage: Component<{ active: boolean }> = (props) => {
  const [currentPath, setCurrentPath] = createSignal('/');
  const [entries, setEntries] = createSignal<FileEntry[]>([]);
  const [invalidCount, setInvalidCount] = createSignal(0);
  const [inaccessibleCount, setInaccessibleCount] = createSignal(0);
  const [showInvalid, setShowInvalid] = createSignal(false);
  const [total, setTotal] = createSignal(0);
  const [hasMore, setHasMore] = createSignal(false);
  const [loadingMore, setLoadingMore] = createSignal(false);
  const [problems, setProblems] = createSignal<FileEntry[]>([]);
  const [problemTotal, setProblemTotal] = createSignal(0);
  const [problemHasMore, setProblemHasMore] = createSignal(false);
  const [problemsLoading, setProblemsLoading] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);
  const [loading, setLoading] = createSignal(false);
  const [devMode, setDevMode] = createSignal(false);
  const [uploadPath, setUploadPath] = createSignal('');
  const [fileChosenName, setFileChosenName] = createSignal<string | null>(null);
  const [newFolderName, setNewFolderName] = createSignal('');
  let fileInputRef: HTMLInputElement | undefined;
  const [chosenFile, setChosenFile] = createSignal<File | null>(null);
  let folderInputRef: HTMLInputElement | undefined;
  const [folderUploadItems, setFolderUploadItems] = createSignal<FolderUploadItem[]>([]);
  const [folderUploading, setFolderUploading] = createSignal(false);
  const [folderUploadCompleted, setFolderUploadCompleted] = createSignal(0);
  const [folderUploadCurrent, setFolderUploadCurrent] = createSignal('');

  const [editor, setEditor] = createSignal<EditorState>(initialEditor);
  const [folderDownload, setFolderDownload] = createSignal<FolderDownloadState | null>(null);

  const dirtyEditor = () => editor().open && editor().content !== editor().baseline;
  const sortEntries = (items: FileEntry[]) =>
    items.slice().sort((a, b) =>
      Number(!!a.invalid_name) - Number(!!b.invalid_name) ||
      Number(b.is_dir) - Number(a.is_dir) ||
      (a.name || a.name_hex || '').localeCompare(b.name || b.name_hex || ''),
    );
  const visibleEntries = () =>
    showInvalid() ? sortEntries([...entries(), ...problems()]) : entries();
  const folderUploadName = () => folderUploadItems()[0]?.relativePath.split('/')[0] ?? '';
  const folderUploadSize = () =>
    folderUploadItems().reduce((total, item) => total + item.file.size, 0);
  const folderUploadProgress = () => {
    const total = folderUploadItems().length;
    return total ? Math.round((folderUploadCompleted() / total) * 100) : 0;
  };

  createEffect(() => {
    markDirty('files', dirtyEditor() || !!newFolderName() || !!uploadPath() ||
      chosenFile() !== null || folderUploadItems().length > 0);
  });
  onCleanup(() => markDirty('files', false));
  onCleanup(() => folderDownload()?.controller.abort());

  const loadList = async () => {
    setError(null);
    setLoading(true);
    try {
      const data = await fetchFileList(currentPath(), { limit: 100 });
      setCurrentPath(data.path || '/');
      setEntries(sortEntries(data.entries ?? []));
      setTotal(data.total ?? (data.entries ?? []).length);
      setHasMore(!!data.has_more);
      setInvalidCount(data.invalid_count ?? 0);
      setInaccessibleCount(data.inaccessible_count ?? 0);
      setProblemTotal((data.invalid_count ?? 0) + (data.inaccessible_count ?? 0));
      setShowInvalid(false);
      setProblems([]);
      setProblemHasMore(false);
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setLoading(false);
    }
  };

  const loadMore = async () => {
    if (loadingMore() || !hasMore()) return;
    setLoadingMore(true);
    try {
      const data = await fetchFileList(currentPath(), {
        offset: entries().length,
        limit: 100,
      });
      setEntries(sortEntries([...entries(), ...(data.entries ?? [])]));
      setTotal(data.total ?? total());
      setHasMore(!!data.has_more);
      setInvalidCount((value) => Math.max(value, data.invalid_count ?? 0));
      setInaccessibleCount((value) => Math.max(value, data.inaccessible_count ?? 0));
    } catch (err) {
      pushToast((err as Error).message, 'error');
    } finally {
      setLoadingMore(false);
    }
  };

  const loadProblems = async (offset: number) => {
    if (problemsLoading()) return;
    setProblemsLoading(true);
    try {
      const data = await fetchFileProblems(currentPath(), { offset, limit: 20 });
      const next = data.entries ?? [];
      setProblems((prev) => (offset === 0 ? next : [...prev, ...next]));
      setProblemTotal(data.total ?? next.length);
      setProblemHasMore(!!data.has_more);
    } catch (err) {
      pushToast((err as Error).message, 'error');
      setShowInvalid(false);
    } finally {
      setProblemsLoading(false);
    }
  };

  const toggleProblems = () => {
    if (showInvalid()) {
      setShowInvalid(false);
      return;
    }
    setShowInvalid(true);
    if (problems().length === 0) void loadProblems(0);
  };

  createEffect(() => {
    void currentPath();
    loadList();
  });

  const toggleDevMode = async () => {
    if (!devMode()) {
      const ok = await requestConfirm({
        title: t('fileDevMode') as string,
        message: t('fileDevModeConfirm') as string,
        confirmLabel: t('fileDevMode') as string,
        cancelLabel: t('automationsCancel') as string,
      });
      if (!ok) return;
    }
    setDevMode(!devMode());
  };

  const handleUpload = async () => {
    if (folderUploading()) return;
    if (!devMode()) {
      pushToast(t('fileDevModeRequired') as string, 'error');
      return;
    }
    const file = chosenFile();
    const target = uploadPath().trim() || (file ? joinPath(currentPath(), file.name) : '');
    if (!file || !target.startsWith('/')) {
      pushToast(t('fileSelectAndPath') as string, 'error');
      return;
    }
    try {
      await uploadFile(target, file);
      setUploadPath('');
      setChosenFile(null);
      setFileChosenName(null);
      if (fileInputRef) fileInputRef.value = '';
      pushToast(t('fileUploadComplete') as string, 'success');
      await loadList();
    } catch (err) {
      pushToast(mutationErrorText(err, t('fileUploadFailed') as string), 'error');
    }
  };

  const handleCreateFolder = async () => {
    if (folderUploading()) return;
    if (!devMode()) {
      pushToast(t('fileDevModeRequired') as string, 'error');
      return;
    }
    const name = newFolderName().trim();
    if (!name) {
      pushToast(t('fileFolderNameRequired') as string, 'error');
      return;
    }
    try {
      await createFolder(joinPath(currentPath(), name));
      setNewFolderName('');
      pushToast(t('fileFolderCreated') as string, 'success');
      await loadList();
    } catch (err) {
      pushToast(mutationErrorText(err, t('fileFolderCreateFailed') as string), 'error');
    }
  };

  const handleDelete = async (entry: FileEntry) => {
    if (folderUploading()) return;
    if (!entryUsable(entry)) return;
    if (!devMode()) {
      pushToast(t('fileDevModeRequired') as string, 'error');
      return;
    }
    const ok = await requestConfirm({
      title: t('fileDelete') as string,
      message: tf('fileDeleteConfirm', { path: entry.path }),
      confirmLabel: t('fileDelete') as string,
      cancelLabel: t('automationsCancel') as string,
      tone: 'danger',
    });
    if (!ok) return;
    try {
      await deletePath(entry.path);
      pushToast(t('fileDeleteComplete') as string, 'success');
      await loadList();
    } catch (err) {
      const msg = mutationErrorText(err, t('fileDeleteFailed') as string);
      if (entry.is_dir && msg.includes('directory_not_empty')) {
        const recursive = await requestConfirm({
          title: t('fileDelete') as string,
          message: tf('fileDeleteDirNotEmpty', { path: entry.path }),
          confirmLabel: t('fileDelete') as string,
          cancelLabel: t('automationsCancel') as string,
          tone: 'danger',
        });
        if (recursive) {
          try {
            await deletePath(entry.path, { recursive: true });
            pushToast(t('fileDeleteComplete') as string, 'success');
            await loadList();
          } catch (err2) {
            pushToast(
              mutationErrorText(err2, t('fileDeleteFailed') as string),
              'error',
            );
          }
        }
      } else {
        pushToast(msg, 'error');
      }
    }
  };

  const handleFolderSelection = (files: FileList | null) => {
    const selected = Array.from(files ?? []);
    setFolderUploadItems([]);
    setFolderUploadCompleted(0);
    setFolderUploadCurrent('');
    if (!selected.length) {
      pushToast(t('fileFolderUploadEmpty') as string, 'error');
      return;
    }

    const items: FolderUploadItem[] = [];
    const paths = new Set<string>();
    let invalidPath = '';
    for (const file of selected) {
      const relativePath = normalizeFolderPath(file);
      if (!relativePath || paths.has(relativePath)) {
        invalidPath = file.webkitRelativePath || file.name;
        break;
      }
      paths.add(relativePath);
      items.push({ file, relativePath });
    }
    const roots = new Set(items.map((item) => item.relativePath.split('/')[0]));
    if (invalidPath || roots.size !== 1) {
      if (folderInputRef) folderInputRef.value = '';
      pushToast(
        tf('fileFolderUploadInvalidPath', { path: invalidPath || [...roots].join(', ') }),
        'error',
      );
      return;
    }
    setFolderUploadItems(items);
  };

  const handleFolderUpload = async () => {
    if (folderUploading()) return;
    if (!devMode()) {
      pushToast(t('fileDevModeRequired') as string, 'error');
      return;
    }
    const items = folderUploadItems();
    const first = items[0];
    if (!first) {
      pushToast(t('fileFolderUploadEmpty') as string, 'error');
      return;
    }
    const basePath = currentPath();
    const confirmed = await requestConfirm({
      title: t('fileUploadFolder') as string,
      message: tf('fileFolderUploadConfirm', {
        name: folderUploadName(),
        count: items.length,
        size: humanSize(folderUploadSize()),
        path: basePath,
      }),
      confirmLabel: t('fileUpload') as string,
      cancelLabel: t('automationsCancel') as string,
    });
    if (!confirmed) return;

    let started = false;
    let succeeded = false;
    let activePath = joinPath(basePath, first.relativePath);
    setFolderUploading(true);
    setFolderUploadCompleted(0);
    setFolderUploadCurrent(first.relativePath);
    try {
      for (const path of folderUploadDirectories(items, basePath)) {
        activePath = path;
        started = true;
        await createFolder(path, { recursive: true });
      }
      for (const [index, item] of items.entries()) {
        activePath = joinPath(basePath, item.relativePath);
        setFolderUploadCurrent(item.relativePath);
        started = true;
        await uploadFile(activePath, item.file);
        setFolderUploadCompleted(index + 1);
      }
      succeeded = true;
      pushToast(t('fileFolderUploadComplete') as string, 'success');
    } catch (err) {
      pushToast(
        tf('fileFolderUploadFailed', {
          path: activePath,
          completed: folderUploadCompleted(),
          total: items.length,
          error: mutationErrorText(err, t('fileUploadFailed') as string),
        }),
        'error',
      );
    } finally {
      if (started) await loadList();
      setFolderUploading(false);
      if (succeeded) {
        setFolderUploadItems([]);
        setFolderUploadCurrent('');
        if (folderInputRef) folderInputRef.value = '';
      }
    }
  };

  let editorRequest = 0;
  const openEditor = async (entry: FileEntry) => {
    const request = ++editorRequest;
    setEditor({
      ...initialEditor,
      open: true,
      path: entry.path,
      loading: true,
      readOnly: !devMode(),
    });
    try {
      const { content } = await fetchFileContent(entry.path);
      if (request !== editorRequest) return;
      setEditor((prev) => ({
        ...prev,
        content,
        baseline: content,
        loading: false,
      }));
    } catch (err) {
      if (request !== editorRequest) return;
      setEditor((prev) => ({
        ...prev,
        error: (err as Error).message,
        loading: false,
      }));
    }
  };

  const entryUsable = (entry: FileEntry) =>
    entry.accessible !== false && !entry.invalid_name && !!entry.path;

  const handleEntryActivate = async (entry: FileEntry) => {
    if (!entryUsable(entry)) return;
    if (entry.is_dir) {
      setCurrentPath(entry.path);
      return;
    }
    if (!isEditable(entry.path)) {
      pushToast(
        tf('fileUnsupportedAction', {
          action: devMode() ? (t('fileEdit') as string) : (t('filePreview') as string),
        }),
        'error',
      );
      return;
    }
    await openEditor(entry);
  };

  const handleDownloadFolder = async (entry: FileEntry) => {
    if (!entryUsable(entry)) return;
    if (folderDownload()) return;
    const controller = new AbortController();
    setFolderDownload({
      path: entry.path,
      name: entry.name,
      progress: 0,
      controller,
    });
    try {
      const blob = await downloadFolderTar(
        entry.path,
        (done, total) => {
          setFolderDownload((prev) =>
            prev?.path === entry.path
              ? { ...prev, progress: Math.round((done / total) * 100) }
              : prev,
          );
        },
        controller.signal,
      );
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = entry.name + '.tar';
      a.click();
      URL.revokeObjectURL(url);
      pushToast(t('fileDownloadFolderDone') as string, 'success');
    } catch (err) {
      if ((err as Error).name === 'AbortError') {
        pushToast(t('fileDownloadFolderCancelled') as string, 'info');
      } else {
        pushToast((err as Error).message || (t('fileDownloadFolderFailed') as string), 'error');
      }
    } finally {
      setFolderDownload((prev) => (prev?.path === entry.path ? null : prev));
    }
  };

  const cancelFolderDownload = () => {
    folderDownload()?.controller.abort();
  };

  const reloadEditor = async () => {
    const state = editor();
    if (!state.path) return;
    if (dirtyEditor()) {
      const ok = await requestConfirm({
        title: t('unsavedTitle') as string,
        message: t('unsavedRefreshBody') as string,
        confirmLabel: t('unsavedDiscard') as string,
        cancelLabel: t('unsavedStay') as string,
        tone: 'danger',
      });
      if (!ok) return;
    }
    const request = ++editorRequest;
    setEditor({ ...state, loading: true, error: null });
    try {
      const { content } = await fetchFileContent(state.path);
      if (request !== editorRequest) return;
      setEditor((prev) => ({
        ...prev,
        content,
        baseline: content,
        loading: false,
      }));
    } catch (err) {
      if (request === editorRequest) setEditor((prev) => ({ ...prev, error: (err as Error).message, loading: false }));
    }
  };

  const saveEditor = async () => {
    if (folderUploading()) return;
    const state = editor();
    if (!state.path) return;
    if (state.readOnly) {
      pushToast(t('fileDevModeRequired') as string, 'error');
      return;
    }
    const request = ++editorRequest;
    setEditor({ ...state, saving: true, error: null });
    try {
      await saveFileContent(state.path, state.content);
      if (request !== editorRequest) return;
      setEditor((prev) => ({ ...prev, baseline: state.content, saving: false }));
      pushToast(t('fileEditorSaved') as string, 'success');
      await loadList();
    } catch (err) {
      if (request === editorRequest) {
        setEditor((prev) => ({
          ...prev,
          saving: false,
          error: mutationErrorText(err, t('fileEditorSaveError') as string),
        }));
      }
    }
  };

  const closeEditor = async () => {
    if (dirtyEditor()) {
      const ok = await requestConfirm({
        title: t('unsavedTitle') as string,
        message: t('unsavedConfirmLeave') as string,
        confirmLabel: t('unsavedDiscard') as string,
        cancelLabel: t('unsavedStay') as string,
        tone: 'danger',
      });
      if (!ok) return;
    }
    ++editorRequest;
    setEditor(initialEditor);
  };

  const navigateToParent = () => setCurrentPath(parentOf(currentPath()));

  return (
    <TabShell>
      <PageHeader
        title={t('navFiles') as string}
        actions={
          <div class="flex items-center gap-2 flex-wrap">
            <Button
              size="sm"
              variant="secondary"
              active={devMode()}
              onClick={() => void toggleDevMode()}
              disabled={folderUploading()}
            >
              {devMode() ? t('fileDevModeOn') : t('fileDevMode')}
            </Button>
            <Button size="sm" variant="secondary" onClick={loadList} disabled={loading()}>
              {t('fileRefresh')}
            </Button>
          </div>
        }
      />
      <Show when={error()}>
        <div class="px-5 pt-4">
          <Banner kind="error" message={error() ?? undefined} />
        </div>
      </Show>
      <div class="px-5 pt-4 flex flex-wrap items-center gap-2">
        <Button
          size="sm"
          variant="secondary"
          onClick={navigateToParent}
          disabled={currentPath() === '/'}
        >
          {t('fileUpDir')}
        </Button>
        <code class="file-path inline-flex items-center h-9 px-3 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] text-[0.82rem] font-mono text-[var(--color-text-secondary)]">
          {currentPath()}
        </code>
      </div>

      <Show when={devMode()}>
        <div class="px-5 pt-3 flex flex-wrap gap-2 items-center">
          <input
            type="text"
            placeholder={t('fileNewFolder') as string}
            class="flex-1 min-w-[180px] max-w-sm text-[0.82rem] h-9"
            value={newFolderName()}
            onInput={(event) => setNewFolderName(event.currentTarget.value)}
            disabled={folderUploading()}
          />
          <Button
            size="sm"
            variant="secondary"
            onClick={handleCreateFolder}
            disabled={folderUploading()}
          >
            {t('fileCreateFolder')}
          </Button>
        </div>
        <div class="px-5 pt-3 flex flex-wrap gap-2 items-center">
          <input
            type="text"
            placeholder={t('fileUploadPath') as string}
            class="flex-1 min-w-[180px] max-w-sm text-[0.82rem] h-9"
            value={uploadPath()}
            onInput={(event) => setUploadPath(event.currentTarget.value)}
            disabled={folderUploading()}
          />
          <div class="flex items-center gap-2 flex-1 min-w-[180px] h-9 px-2 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)]">
            <input
              ref={fileInputRef}
              type="file"
              class="hidden"
              onChange={(event) => {
                const file = event.currentTarget.files?.[0] ?? null;
                setChosenFile(file);
                setFileChosenName(file?.name ?? null);
                if (file) {
                  setUploadPath(joinPath(currentPath(), file.name));
                }
              }}
            />
            <Button
              variant="ghost"
              size="xs"
              onClick={() => fileInputRef?.click()}
              disabled={folderUploading()}
            >
              {t('fileChoose')}
            </Button>
            <span class="text-[0.82rem] text-[var(--color-text-muted)] flex-1 truncate">
              {fileChosenName() ?? t('fileNoFileSelected')}
            </span>
          </div>
          <Button size="sm" variant="primary" onClick={handleUpload} disabled={folderUploading()}>
            {t('fileUpload')}
          </Button>
        </div>
        <div class="px-5 pt-3 flex flex-wrap gap-2 items-center">
          <div class="file-upload-control flex items-center gap-2 flex-1 min-w-[280px] h-9 px-2 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)]">
            <input
              ref={(element) => {
                folderInputRef = element;
                element.webkitdirectory = true;
              }}
              type="file"
              multiple
              class="hidden"
              onChange={(event) => handleFolderSelection(event.currentTarget.files)}
            />
            <Button
              variant="ghost"
              size="xs"
              onClick={() => folderInputRef?.click()}
              disabled={folderUploading()}
            >
              {t('fileChooseFolder')}
            </Button>
            <span class="text-[0.82rem] text-[var(--color-text-muted)] flex-1 truncate">
              {folderUploadItems().length
                ? tf('fileFolderSelectionSummary', {
                    name: folderUploadName(),
                    count: folderUploadItems().length,
                    size: humanSize(folderUploadSize()),
                  })
                : t('fileNoFolderSelected')}
            </span>
          </div>
          <Button
            size="sm"
            variant="primary"
            onClick={handleFolderUpload}
            disabled={folderUploading() || !folderUploadItems().length}
          >
            {t('fileUploadFolder')}
          </Button>
        </div>
        <Show when={folderUploading()}>
          <div class="px-5 pt-2">
            <div class="mb-1.5 flex items-center justify-between gap-3 text-[0.76rem] text-[var(--color-text-muted)]">
              <span class="min-w-0 truncate" title={folderUploadCurrent()}>
                {tf('fileFolderUploading', {
                  completed: folderUploadCompleted(),
                  total: folderUploadItems().length,
                  path: folderUploadCurrent(),
                })}
              </span>
              <span>{folderUploadProgress()}%</span>
            </div>
            <div class="h-2 overflow-hidden rounded-full bg-white/[0.08]">
              <div
                class="h-full rounded-full bg-[var(--color-accent)] transition-[width] duration-200"
                style={{ width: `${folderUploadProgress()}%` }}
              />
            </div>
          </div>
        </Show>
      </Show>

      <div class="p-5">
        <Show when={invalidCount() + inaccessibleCount() > 0}>
          <div class="mb-3 rounded-[var(--radius-sm)] border border-[rgba(246,173,85,0.35)] bg-[rgba(246,173,85,0.07)] px-3 py-2.5 text-[0.8rem] text-[var(--color-orange)]" role="alert">
            <div class="font-medium">
              {tf('fileInvalidCount', { count: invalidCount() + inaccessibleCount() })}
            </div>
            <div class="mt-0.5 text-[0.72rem] opacity-90">
              {t('fileInvalidHint') as string}
            </div>
            <button
              type="button"
              class="mt-1.5 rounded border border-[rgba(246,173,85,0.35)] px-2 py-1 text-[0.7rem] font-medium hover:bg-[rgba(246,173,85,0.08)]"
              aria-expanded={showInvalid()}
              onClick={toggleProblems}
            >
              {showInvalid() ? (t('fileHideInvalid') as string) : (t('fileShowInvalid') as string)}
            </button>
          </div>
        </Show>
        <div class="files-table rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] overflow-x-auto">
          <table class="w-full">
            <thead>
              <tr class="bg-[var(--color-bg-card)]">
                <th class="text-left px-4 py-2.5 text-[0.72rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                  {t('fileColName')}
                </th>
                <th class="text-left px-4 py-2.5 text-[0.72rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                  {t('fileColType')}
                </th>
                <th class="text-left px-4 py-2.5 text-[0.72rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                  {t('fileColSize')}
                </th>
                <th class="text-left px-4 py-2.5 text-[0.72rem] font-bold uppercase tracking-wider text-[var(--color-text-muted)]">
                  {t('fileColActions')}
                </th>
              </tr>
            </thead>
            <tbody>
              <Show
                when={entries().length > 0}
                fallback={
                  <tr>
                    <td colspan={4} class="px-4 py-6 text-center text-[var(--color-text-muted)]">
                      {t('fileEmpty')}
                    </td>
                  </tr>
                }
              >
                <For each={visibleEntries()}>
                  {(entry) => (
                    <tr class={[
                      'border-t border-[var(--color-border-subtle)]',
                      entryUsable(entry) ? 'hover:bg-white/[0.02]' : 'bg-[rgba(246,173,85,0.04)]',
                    ].join(' ')}>
                      <td
                        class="px-4 py-2.5 text-[0.88rem] text-[var(--color-text-primary)] break-all"
                        onClick={() => {
                          if (entryUsable(entry)) void handleEntryActivate(entry);
                        }}
                      >
                        <Show
                          when={entryUsable(entry)}
                          fallback={
                            <div class="flex min-w-0 flex-col gap-1">
                              <span class="font-medium text-[var(--color-orange)]">
                                {entry.invalid_name
                                  ? (t('fileInvalidEntry') as string)
                                  : (t('fileInaccessibleEntry') as string)}
                              </span>
                              <Show when={entry.name_hex && !entry.encoding_lossy}>
                                <div class="flex min-w-0 items-center gap-1.5">
                                  <code class="min-w-0 truncate font-mono text-[0.66rem] text-[var(--color-text-muted)]" title={entry.name_hex}>
                                    {entry.name_hex}
                                  </code>
                                  <button
                                    type="button"
                                    class="inline-flex h-5 w-5 shrink-0 items-center justify-center rounded text-[var(--color-text-muted)] hover:bg-white/[0.06]"
                                    aria-label={t('chatCopy') as string}
                                    onClick={() => {
                                      void navigator.clipboard.writeText(entry.name_hex ?? '').then(
                                        () => pushToast(t('chatCopied') as string, 'success', 1600),
                                        () => undefined,
                                      );
                                    }}
                                  >
                                    <Copy class="h-3 w-3" />
                                  </button>
                                </div>
                              </Show>
                              <Show when={entry.encoding_lossy}>
                                <span class="text-[0.66rem] text-[var(--color-text-muted)]">
                                  {t('fileNameLost') as string}
                                </span>
                              </Show>
                              <Show when={!entry.invalid_name && entry.name}>
                                <span class="text-[0.7rem] text-[var(--color-text-muted)]">{entry.name}</span>
                              </Show>
                            </div>
                          }
                        >
                          <span
                            class="cursor-pointer hover:underline"
                          >
                            {entry.name}
                          </span>
                        </Show>
                      </td>
                      <td class="px-4 py-2.5 text-[0.82rem] text-[var(--color-text-secondary)]">
                        <Show when={entryUsable(entry)} fallback={<span class="text-[var(--color-text-muted)]">—</span>}>
                          <span class="cursor-pointer" onClick={() => void handleEntryActivate(entry)}>
                            {entry.is_dir ? t('fileTypeFolder') : t('fileTypeFile')}
                          </span>
                        </Show>
                      </td>
                      <td class="px-4 py-2.5 text-[0.82rem] text-[var(--color-text-secondary)]">
                        <Show when={entryUsable(entry)} fallback={<span class="text-[var(--color-text-muted)]">—</span>}>
                          {entry.is_dir ? '—' : humanSize(entry.size ?? 0)}
                        </Show>
                      </td>
                      <td class="px-4 py-2.5">
                        <Show
                          when={entryUsable(entry)}
                          fallback={
                            <span class="text-[0.7rem] text-[var(--color-text-muted)]">
                              {t('fileActionsDisabled') as string}
                            </span>
                          }
                        >
                        <div
                          class="flex flex-wrap items-center gap-1.5"
                          onClick={(event) => event.stopPropagation()}
                        >
                          <Show
                            when={entry.is_dir}
                            fallback={
                              <a
                                href={downloadHref(entry.path)}
                                target="_blank"
                                rel="noopener"
                                class="inline-flex h-8 w-8 items-center justify-center rounded-[var(--radius-sm)] text-white hover:bg-white/[0.05]"
                                title={t('fileDownload') as string}
                                aria-label={t('fileDownload') as string}
                              >
                                <HardDriveDownload class="h-4 w-4 shrink-0" />
                              </a>
                            }
                          >
                            <button
                              type="button"
                              class="inline-flex h-8 w-8 items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-text-primary)] hover:bg-white/[0.05] disabled:opacity-50 disabled:cursor-not-allowed"
                              disabled={folderDownload() !== null}
                              onClick={() => void handleDownloadFolder(entry)}
                              title={t('fileDownloadFolder') as string}
                              aria-label={t('fileDownloadFolder') as string}
                            >
                              <HardDriveDownload class="h-4 w-4 shrink-0" />
                            </button>
                          </Show>
                          <button
                            type="button"
                            class="inline-flex h-8 w-8 items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-danger)] hover:bg-[rgba(248,113,113,0.08)] disabled:cursor-not-allowed disabled:opacity-50"
                            disabled={!devMode() || folderUploading()}
                            onClick={() => void handleDelete(entry)}
                            title={t('fileDelete') as string}
                            aria-label={t('fileDelete') as string}
                          >
                            <Trash2 class="h-4 w-4 shrink-0" />
                          </button>
                        </div>
                        </Show>
                      </td>
                    </tr>
                  )}
                </For>
              </Show>
            </tbody>
          </table>
          <Show when={hasMore()}>
            <div class="flex justify-center border-t border-[var(--color-border-subtle)] p-3">
              <Button size="sm" variant="secondary" disabled={loadingMore()} onClick={() => void loadMore()}>
                {loadingMore() ? (t('statusLoading') as string) : (t('fileLoadMore') as string)}
              </Button>
            </div>
          </Show>
          <Show when={showInvalid() && problemHasMore()}>
            <div class="flex justify-center border-t border-[var(--color-border-subtle)] p-3">
              <Button size="sm" variant="secondary" disabled={problemsLoading()} onClick={() => void loadProblems(problems().length)}>
                {problemsLoading() ? (t('statusLoading') as string) : (t('fileLoadMoreProblems') as string)}
              </Button>
            </div>
          </Show>
        </div>
      </div>

      <FileEditorModal
        state={editor}
        writeBusy={folderUploading()}
        onClose={() => void closeEditor()}
        onContentChange={(value) => setEditor((prev) => ({ ...prev, content: value }))}
        onReload={() => void reloadEditor()}
        onSave={saveEditor}
      />
      <Show when={props.active}><FolderDownloadPopup state={folderDownload} onCancel={cancelFolderDownload} /></Show>
    </TabShell>
  );
};

const FolderDownloadPopup: Component<{
  state: () => FolderDownloadState | null;
  onCancel: () => void;
}> = (props) => {
  const progressWidth = () => `${Math.max(0, Math.min(100, props.state()?.progress ?? 0))}%`;

  return (
    <Show when={props.state()}>
      {(download) => (
        <Portal>
          <div
            class="fixed bottom-5 right-5 z-[1100] w-[min(22rem,calc(100vw-2.5rem))] rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] shadow-[0_18px_48px_rgba(0,0,0,0.38)]"
            role="status"
            aria-live="polite"
          >
            <div class="flex items-start justify-between gap-3 p-4 pb-3">
              <div class="min-w-0">
                <div class="text-[0.86rem] font-semibold text-[var(--color-text-primary)]">
                  {t('fileDownloadingFolder')}
                </div>
                <div class="mt-1 truncate text-[0.76rem] text-[var(--color-text-muted)]">
                  {download().name}
                </div>
              </div>
              <button
                type="button"
                class="inline-flex h-7 w-7 shrink-0 items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-text-secondary)] hover:bg-white/[0.05] hover:text-[var(--color-text-primary)]"
                onClick={props.onCancel}
                title={t('fileDownloadFolderCancel') as string}
                aria-label={t('fileDownloadFolderCancel') as string}
              >
                <X class="h-4 w-4" />
              </button>
            </div>
            <div class="px-4 pb-4">
              <div class="mb-2 flex items-center justify-between gap-3 text-[0.76rem] text-[var(--color-text-muted)]">
                <span class="min-w-0 truncate">{download().path}</span>
                <span>{download().progress}%</span>
              </div>
              <div class="h-2 overflow-hidden rounded-full bg-white/[0.08]">
                <div
                  class="h-full rounded-full bg-[var(--color-accent)] transition-[width] duration-200"
                  style={{ width: progressWidth() }}
                />
              </div>
              <Button class="mt-3 w-full" size="sm" variant="danger-ghost" onClick={props.onCancel}>
                {t('fileDownloadFolderCancel')}
              </Button>
            </div>
          </div>
        </Portal>
      )}
    </Show>
  );
};

const FileEditorModal: Component<{
  state: () => EditorState;
  writeBusy: boolean;
  onClose: () => void;
  onContentChange: (value: string) => void;
  onReload: () => void;
  onSave: () => void;
}> = (props) => {
  return (
    <Modal
      open={props.state().open}
      onClose={props.onClose}
      title={t('fileEditorTitle') as string}
      subtitle={
        <code class="font-mono text-[0.8rem] text-[var(--color-text-muted)]">
          {props.state().path}
        </code>
      }
      actions={
        <>
          <Button
            size="sm"
            variant="secondary"
            onClick={props.onReload}
            disabled={props.state().loading || props.state().saving}
          >
            {t('fileEditorRefresh')}
          </Button>
          <Show when={!props.state().readOnly}>
            <Button
              size="sm"
              variant="primary"
              onClick={props.onSave}
              disabled={props.state().loading || props.state().saving || props.writeBusy}
            >
              {props.state().saving ? '…' : t('fileEditorSave')}
            </Button>
          </Show>
        </>
      }
    >
      <div class="p-5 flex flex-col gap-3">
        <Show when={props.state().error}>
          <Banner kind="error" message={props.state().error ?? undefined} />
        </Show>
        <textarea
          spellcheck={false}
          readonly={props.state().readOnly || props.state().loading}
          class="w-full min-h-[420px] rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] p-4 text-[0.88rem] leading-6 font-mono text-[var(--color-text-primary)] focus:outline-none focus:border-[rgba(232,54,45,0.4)]"
          value={props.state().content}
          onInput={(event) => props.onContentChange(event.currentTarget.value)}
        />
      </div>
    </Modal>
  );
};
