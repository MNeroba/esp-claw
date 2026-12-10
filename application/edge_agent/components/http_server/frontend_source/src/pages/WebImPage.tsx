import { DropdownMenu } from '@kobalte/core/dropdown-menu';
import {
  LoaderCircle,
  MessageSquare,
  MoreHorizontal,
  PanelLeft,
  Plus,
  Search,
} from 'lucide-solid';
import {
  For,
  Show,
  createEffect,
  createSignal,
  on,
  onCleanup,
  useContext,
  onMount,
  type Component,
} from 'solid-js';

import {
  createFolder,
  deletePath,
  fetchAutomationDrafts,
  previewAutomationSchedule,
  runAutomationDraftAction,
  uploadFile,
  type AutomationDraft,
  type WebImMessage,
  type WebImSession,
} from '../api/client';
import { createWebChat } from '../state/webim';
import { RouteActiveContext, useDirtyTracker } from '../state/dirty';
import { t, tf } from '../i18n';
import {
  automationDraftActionErrorText,
  formatDateTimeMs,
  isDraftGone,
} from '../utils/automations';
import { formatBytes, formatDuration } from '../utils/format';
import { ImageOptimizationError, optimizeImage, type ImageQuality } from '../utils/imageOptimization';
import { mutationErrorText } from '../utils/mutation';
import { requestAutomationsRefresh } from '../state/automations';
import { pushToast } from '../state/toast';
import { requestConfirm } from '../state/confirm';
import {
  appConfig,
  appStatus,
  ensureConfigGroups,
  reloadStatus,
  saveConfig,
} from '../state/config';
import { Button } from '../components/ui/Button';
import { Modal } from '../components/ui/Modal';
import { ChatMessage, SystemNotice, parseSystemNote } from '../components/webim/ChatMessage';
import { ChatComposer, type AttachmentMeta } from '../components/webim/ChatComposer';
import { ChatProgress } from '../components/webim/ChatProgress';
import { loadMarkdownRuntime } from '../components/webim/MarkdownMessage';
import {
  AutomationDraftCards,
  type DraftFeedback,
} from '../components/automations/AutomationDraftCards';

const DRAFT_POLL_MS = 5000;
const PROGRESS_POLL_MS = 1000;
const MAX_IMAGES = 4;
const MAX_IMAGE_BYTES = 512 * 1024;

type SessionFilter = 'all' | 'web' | 'telegram' | 'automation';

function sourceKind(source: string): string {
  return source === 'local' ? 'web' : source;
}

function sourceLabel(source: string): string {
  const kind = sourceKind(source);
  if (kind === 'web') return t('chatFilterWeb') as string;
  if (kind === 'telegram') return t('chatFilterTelegram') as string;
  if (kind === 'automation') return t('chatFilterAutomation') as string;
  return source;
}

export const WebImPage: Component = () => {
  const routeActive = useContext(RouteActiveContext);
  const chat = createWebChat(routeActive);
  const [sidebar, setSidebar] = createSignal(true);
  const [search, setSearch] = createSignal('');
  const [sourceFilter, setSourceFilter] = createSignal<SessionFilter>('all');
  const [menu, setMenu] = createSignal('');
  const [dialog, setDialog] = createSignal<{ kind: 'rename' | 'delete'; session: WebImSession }>();
  const [title, setTitle] = createSignal('');
  const [actionError, setActionError] = createSignal('');
  const [saving, setSaving] = createSignal(false);
  const [uploading, setUploading] = createSignal(false);
  const [imageStatus, setImageStatus] = createSignal('');
  const [newMessages, setNewMessages] = createSignal(false);
  const [drafts, setDrafts] = createSignal<AutomationDraft[]>([]);
  const [draftBusyId, setDraftBusyId] = createSignal<string | null>(null);
  const [draftFeedback, setDraftFeedback] = createSignal<Record<string, DraftFeedback>>({});
  const [draftResult, setDraftResult] = createSignal('');
  const [nextRuns, setNextRuns] = createSignal<Record<string, number>>({});
  const [attachmentMeta, setAttachmentMeta] = createSignal<Record<string, AttachmentMeta>>({});
  const [modelOpen, setModelOpen] = createSignal(false);
  const [modelDraft, setModelDraft] = createSignal('');
  const [modelSaving, setModelSaving] = createSignal(false);
  const [modelError, setModelError] = createSignal('');
  const [cancelNotice, setCancelNotice] = createSignal('');
  const [now, setNow] = createSignal(Date.now());
  useDirtyTracker('webim', () => uploading() || Object.values(chat.threads).some(thread =>
    thread.draft.length > 0 || thread.files.length > 0 || thread.pending?.state === 'sending'));

  let draftBusy = false;
  let draftRefreshPending = false;
  let draftDisposed = false;
  let draftResultTimer: number | undefined;
  let messagesEl: HTMLDivElement | undefined;
  let modelRef: HTMLDivElement | undefined;
  let renderedSession = '';
  let renderedCount = 0;
  const previewed = new Set<string>();
  const previewBusy = new Set<string>();

  const label = (session?: WebImSession) =>
    session?.title || (session?.source && sourceKind(session.source) !== 'web'
      ? `${sourceLabel(session.source)} · ${session.alias}`
      : (t('chatNew') as string));
  const pending = () => chat.thread().pending;
  const running = () => chat.thread().run === 'running';
  const queued = () =>
    chat.thread().run === 'queued' ||
    (chat.thread().run === 'idle' && pending()?.state === 'accepted');
  const cancelling = () => chat.thread().cancelling === true;
  const busy = () =>
    running() || queued() || cancelling() || pending()?.state === 'sending';
  const canSend = () =>
    chat.online() &&
    (!chat.active() || !!chat.session()?.can_send) &&
    !uploading() &&
    !busy() &&
    pending()?.state !== 'sending';
  const elapsed = () => {
    const started = chat.thread().runStartedAt;
    return started > 0 ? Math.max(0, now() - started) : 0;
  };
  const currentModel = () => appStatus()?.agent?.model || '';
  const provider = () => appStatus()?.llm?.provider || '—';
  const reasoning = () => appConfig().llm_reasoning_effort || '—';
  const savedModel = () => appConfig().llm_model || '';
  const globalAgentBusy = () => {
    const agent = appStatus()?.agent;
    const state = agent?.state ?? '';
    const activeState =
      !!state && state !== 'Idle' && state !== 'Error' && state !== 'Unavailable';
    return activeState || (agent?.queue_size ?? 0) > 0;
  };
  const modelLocked = () => busy() || globalAgentBusy();

  const visibleSessions = () => {
    const keyword = search().trim().toLowerCase();
    const filter = sourceFilter();
    return chat.sessions().filter((session) => {
      const kind = sourceKind(session.source);
      if (filter === 'automation') {
        if (kind !== 'automation') return false;
      } else if (filter === 'web') {
        if (kind !== 'web') return false;
      } else if (filter === 'telegram') {
        if (kind !== 'telegram') return false;
      } else if (kind === 'automation') {
        // Autonomous sessions are opt-in; they must not clutter normal chats.
        return false;
      }
      if (!keyword) return true;
      return `${session.title} ${session.alias} ${session.session}`.toLowerCase().includes(keyword);
    });
  };

  const bottom = () => {
    if (messagesEl) {
      messagesEl.scrollTop = messagesEl.scrollHeight;
      chat.scroll(messagesEl.scrollTop);
    }
    setNewMessages(false);
  };
  const select = (id: string) => {
    setMenu('');
    if (window.innerWidth < 768) setSidebar(false);
    setNewMessages(false);
    setActionError('');
    void chat.select(id);
  };
  const fresh = () => {
    chat.fresh();
    if (window.innerWidth < 768) setSidebar(false);
    setMenu('');
    setActionError('');
  };
  const openDialog = (kind: 'rename' | 'delete', session: WebImSession) => {
    setDialog({ kind, session });
    setTitle(label(session));
    setMenu('');
    setActionError('');
  };
  const commit = async () => {
    const current = dialog();
    if (!current || saving()) return;
    setSaving(true);
    setActionError('');
    try {
      if (current.kind === 'rename') await chat.rename(current.session.session, title().trim());
      else await chat.remove(current.session.session);
      setDialog(undefined);
    } catch (e) {
      setActionError(mutationErrorText(e, t('chatActionFailed') as string));
    } finally {
      setSaving(false);
    }
  };

  const uploadMany = async (files: File[]) => {
    if (uploading() || busy()) return;
    setActionError('');
    const id = chat.active();
    const current = chat.thread().files.length;
    if (current + files.length > MAX_IMAGES) {
      setActionError(tf('chatAttachmentLimit', { max: MAX_IMAGES }));
      return;
    }
    const quality = (appConfig().image_quality as ImageQuality) || 'balanced';
    const autoOptimize = appConfig().image_auto_optimize !== 'false';
    const configuredMax = Number(appConfig().llm_default_image_max_bytes || MAX_IMAGE_BYTES);
    const maxBytes = Math.min(512 * 1024, Number.isFinite(configuredMax) && configuredMax > 0
      ? configuredMax : MAX_IMAGE_BYTES);
    setUploading(true);
    const added: string[] = [];
    const discardAdded = () => {
      const pending = [...added];
      added.length = 0;
      for (const path of pending) void deletePath(path).catch(() => undefined);
    };
    try {
      await createFolder('/inbox/webim', { recursive: true });
      const meta: Record<string, AttachmentMeta> = { ...attachmentMeta() };
      for (const [index, file] of files.entries()) {
        if (!file.type.startsWith('image/')) {
          discardAdded();
          setActionError(t('chatAttachmentType') as string);
          setImageStatus(t('imageProcessingFailed') as string);
          return;
        }
        setImageStatus(t('imagePreparing') as string);
        setImageStatus(t('imageOptimizing') as string);
        let optimized;
        try {
          optimized = await optimizeImage(file, quality, maxBytes, autoOptimize);
        } catch (error) {
          const code = error instanceof ImageOptimizationError ? error.code : 'encode';
          const message = code === 'stillTooLarge' || code === 'tooLarge'
            ? tf('chatAttachmentTooLarge', { size: formatBytes(file.size), max: formatBytes(maxBytes) })
            : t('imageProcessingFailed') as string;
          discardAdded();
          setActionError(message);
          setImageStatus(t('imageProcessingFailed') as string);
          return;
        }
        const safe = optimized.file.name.replace(/[^a-zA-Z0-9._-]/g, '_').replace(/\.{2,}/g, '_');
        const dot = safe.lastIndexOf('.');
        const ext = dot > 0 ? safe.slice(dot).slice(0, 8) : '';
        const name = (dot > 0 ? safe.slice(0, dot) : safe).slice(0, 110) || 'image';
        const nonce = globalThis.crypto?.randomUUID?.() ?? Math.random().toString(36).slice(2);
        const path = `/inbox/webim/${Date.now().toString(36)}_${nonce}_${index}_${name}${ext}`;
        setImageStatus(t('imageUploading') as string);
        await uploadFile(path, optimized.file);
        added.push(path);
        meta[path] = {
          name: optimized.originalName,
          size: optimized.size,
          originalSize: optimized.originalSize,
          width: optimized.width,
          height: optimized.height,
          originalWidth: optimized.originalWidth,
          originalHeight: optimized.originalHeight,
          optimized: optimized.optimized,
        };
      }
      setAttachmentMeta(meta);
      chat.files(id, [...(chat.threads[id]?.files ?? []), ...added]);
      setImageStatus(t('imageReady') as string);
    } catch (e) {
      // Never leave half-uploaded files in DATA when the attachment set failed.
      discardAdded();
      setImageStatus(t('imageProcessingFailed') as string);
      setActionError(
        tf('chatUploadFailed', {
          error: mutationErrorText(e, t('automationsRequestFailed') as string),
        }),
      );
    } finally {
      setUploading(false);
      if (!actionError()) setImageStatus(t('imageReady') as string);
    }
  };

  const removeAttachment = (path: string) => {
    const id = chat.active();
    chat.files(id, (chat.threads[id]?.files ?? []).filter((item) => item !== path));
    const meta = { ...attachmentMeta() };
    delete meta[path];
    setAttachmentMeta(meta);
    void deletePath(path).catch(() => undefined);
  };

  const sendMessage = async (retry = false) => {
    bottom();
    await chat.send(retry);
    await loadDrafts();
  };

  const stop = async () => {
    if (chat.thread().cancelling) return;
    const ok = await chat.cancel();
    if (draftDisposed || !routeActive()) return;
    if (ok) {
      setCancelNotice(t('chatStopped') as string);
      window.setTimeout(() => setCancelNotice(''), 4000);
    } else {
      pushToast(t('chatStopFailed') as string, 'error', 5000);
    }
  };

  const copyText = async (text: string) => {
    try {
      await navigator.clipboard.writeText(text);
      pushToast(t('chatCopied') as string, 'success', 1800);
    } catch {
      pushToast(t('chatCopy') as string, 'error', 2500);
    }
  };

  const previousUser = (message: WebImMessage): WebImMessage | undefined => {
    const messages = chat.thread().messages;
    const index = messages.findIndex((item) => item.seq === message.seq);
    for (let i = index - 1; i >= 0; i--) {
      if (messages[i]?.role === 'user') return messages[i];
    }
    return undefined;
  };

  const retryMessage = async (message: WebImMessage) => {
    const user = previousUser(message);
    if (!user || busy()) return;
    const ok = await requestConfirm({
      title: t('chatRetryConfirmTitle') as string,
      message: t('chatRetryConfirmBody') as string,
      confirmLabel: t('chatRetryAction') as string,
      cancelLabel: t('automationsCancel') as string,
    });
    if (!ok) return;
    bottom();
    await chat.replay(user.text);
  };

  const continueMessage = async () => {
    if (busy()) return;
    bottom();
    await chat.replay(t('chatContinuePrompt') as string);
  };

  const loadDrafts = async () => {
    if (draftDisposed || !routeActive()) return;
    if (draftBusy) {
      draftRefreshPending = true;
      return;
    }
    const session = chat.active();
    if (!session) {
      setDrafts([]);
      return;
    }
    draftBusy = true;
    try {
      const items = await fetchAutomationDrafts(session);
      if (draftDisposed || !routeActive() || chat.active() !== session) return;
      setDrafts((prev) => {
        const byId = new Map(prev.map((draft) => [draft.id, draft]));
        const next = items.map((item) => byId.get(item.id) ?? item);
        if (next.length === prev.length && next.every((item, index) => item === prev[index])) {
          return prev;
        }
        return next;
      });
    } catch {
      /* Keep current cards on a transient failure. */
    } finally {
      draftBusy = false;
      if (draftRefreshPending && !draftDisposed) {
        draftRefreshPending = false;
        void loadDrafts();
      }
    }
  };

  const actOnDraft = async (draft: AutomationDraft, action: 'confirm' | 'cancel') => {
    if (draftBusyId()) return;
    setDraftBusyId(draft.id);
    setDraftFeedback((prev) => {
      const next = { ...prev };
      delete next[draft.id];
      return next;
    });
    try {
      const response = await runAutomationDraftAction(
        draft.id,
        action,
        chat.active(),
        draft.def,
      );
      setDrafts((prev) => prev.filter((item) => item.id !== draft.id));
      const name = draft.def.name?.trim() || draft.id;
      setDraftResult(
        action === 'confirm'
          ? tf('automationsDraftCreatedShort', { name })
          : tf('automationsDraftCancelledShort', { name }),
      );
      if (draftResultTimer !== undefined) window.clearTimeout(draftResultTimer);
      draftResultTimer = window.setTimeout(() => setDraftResult(''), 5000);
      requestAutomationsRefresh();
      void loadDrafts();
      if (action === 'confirm' && response.id) {
        pushToast(tf('automationsDraftConfirmed', { name, id: response.id }), 'success', 4000);
      }
    } catch (error) {
      const message = automationDraftActionErrorText(
        error,
        t('automationsRequestFailed') as string,
      );
      setDraftFeedback((prev) => ({ ...prev, [draft.id]: { kind: 'error', text: message } }));
      if (isDraftGone(error)) {
        setDrafts((prev) => prev.filter((item) => item.id !== draft.id));
        requestAutomationsRefresh();
      }
    } finally {
      setDraftBusyId(null);
    }
  };

  const openModelMenu = () => {
    if (modelLocked()) return;
    setModelDraft(savedModel() || currentModel());
    setModelError('');
    setModelOpen(!modelOpen());
  };

  const applyModel = async () => {
    const value = modelDraft().trim();
    if (!value) {
      setModelError(t('chatModelEmpty') as string);
      return;
    }
    if (modelLocked()) {
      setModelError(t('chatModelBusy') as string);
      return;
    }
    setModelSaving(true);
    setModelError('');
    try {
      await ensureConfigGroups(['llm']);
      await saveConfig({ llm_model: value });
      setModelOpen(false);
      pushToast(t('saveSuccess'), 'success', 5000);
      void reloadStatus().catch(() => undefined);
    } catch (e) {
      setModelError(mutationErrorText(e, t('chatUnknown') as string));
    } finally {
      setModelSaving(false);
    }
  };

  onMount(() => {
    if (window.innerWidth < 768) setSidebar(false);
    void chat.start();
    void ensureConfigGroups(['llm']).catch(() => undefined);
    void loadMarkdownRuntime().catch(() => undefined);
    onCleanup(() => {
      draftDisposed = true;
      if (draftResultTimer !== undefined) window.clearTimeout(draftResultTimer);
    });
  });

  createEffect(on(routeActive, visible => {
    if (!visible) {
      setMenu('');
      return;
    }
    const draftTimer = window.setInterval(() => {
      if (!document.hidden) void loadDrafts();
    }, DRAFT_POLL_MS);
    const progressTimer = window.setInterval(() => {
      if (!document.hidden && running()) void chat.refreshProgress();
    }, PROGRESS_POLL_MS);
    const clockTimer = window.setInterval(() => {
      if (!document.hidden && busy()) setNow(Date.now());
    }, 1000);
    const onVisibility = () => {
      if (!document.hidden) {
        void loadDrafts();
        if (running()) void chat.refreshProgress();
      }
    };
    document.addEventListener('visibilitychange', onVisibility);
    onCleanup(() => {
      window.clearInterval(draftTimer);
      window.clearInterval(progressTimer);
      window.clearInterval(clockTimer);
      document.removeEventListener('visibilitychange', onVisibility);
    });
  }));

  // Drafts are owned by the current session; switching conversations must not
  // show a card that belongs to another request.
  createEffect(() => {
    void chat.active();
    void loadDrafts();
  });

  createEffect(() => {
    if (!modelOpen()) return;
    const onPointerDown = (event: PointerEvent) => {
      if (modelRef?.contains(event.target as Node)) return;
      setModelOpen(false);
    };
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setModelOpen(false);
    };
    document.addEventListener('pointerdown', onPointerDown);
    document.addEventListener('keydown', onKeyDown);
    onCleanup(() => {
      document.removeEventListener('pointerdown', onPointerDown);
      document.removeEventListener('keydown', onKeyDown);
    });
  });

  createEffect(() => {
    if (!routeActive()) return;
    for (const draft of drafts()) {
      if (previewed.has(draft.id) || previewBusy.has(draft.id)) continue;
      previewBusy.add(draft.id);
      void previewAutomationSchedule(draft.def, 1)
        .then((result) => {
          previewed.add(draft.id);
          if (result.next?.[0]) {
            setNextRuns((prev) => ({ ...prev, [draft.id]: result.next[0]! }));
          }
        })
        .catch(() => previewed.add(draft.id))
        .finally(() => previewBusy.delete(draft.id));
    }
  });

  createEffect(() => {
    const id = chat.active();
    const count = chat.thread().messages.length;
    const savedScroll = chat.thread().scroll;
    const switched = renderedSession !== id;
    const added = count > renderedCount;
    renderedSession = id;
    renderedCount = count;
    requestAnimationFrame(() => {
      if (!messagesEl) return;
      if (switched) {
        messagesEl.scrollTop = savedScroll < 0 ? messagesEl.scrollHeight : savedScroll;
        setNewMessages(false);
      } else if (added && (savedScroll < 0 || messagesEl.scrollHeight - messagesEl.clientHeight - savedScroll < 180)) {
        bottom();
      } else if (added) {
        setNewMessages(true);
      }
    });
  });

  const older = async () => {
    if (!messagesEl) return;
    const id = chat.active();
    const height = messagesEl.scrollHeight;
    const top = messagesEl.scrollTop;
    await chat.load(id, true);
    requestAnimationFrame(() => {
      if (messagesEl && chat.active() === id) {
        messagesEl.scrollTop = top + messagesEl.scrollHeight - height;
        chat.scroll(messagesEl.scrollTop);
      }
    });
  };

  const lastAssistantSeq = () => {
    const messages = chat.thread().messages;
    for (let i = messages.length - 1; i >= 0; i--) {
      if (messages[i]?.role !== 'user') return messages[i]!.seq;
    }
    return -1;
  };

  return (
    <div class="web-chat relative flex h-full min-h-0 overflow-hidden rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)]">
      <Show when={sidebar()}>
        <button
          class="absolute inset-0 z-20 bg-black/45 md:hidden"
          aria-label={t('chatCancel') as string}
          onClick={() => setSidebar(false)}
        />
        <aside class="chat-session-sidebar absolute inset-y-0 left-0 z-30 flex w-64 shrink-0 flex-col border-r border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] md:relative md:z-auto">
          <div class="flex items-center justify-between px-3 pt-3">
            <Button class="flex-1 justify-start" variant="ghost" onClick={fresh}>
              <Plus size={17} />
              {t('chatNew')}
            </Button>
            <Button
              variant="ghost"
              size="xs"
              aria-label={t('chatSessions') as string}
              onClick={() => setSidebar(false)}
            >
              <PanelLeft size={17} />
            </Button>
          </div>

          <div class="px-3 pt-3">
            <label class="relative block">
              <Search class="pointer-events-none absolute left-2.5 top-1/2 h-3.5 w-3.5 -translate-y-1/2 text-[var(--color-text-muted)]" />
              <input
                type="search"
                class="w-full py-1.5 pl-8 text-[0.76rem]"
                placeholder={t('chatSearchSessions') as string}
                value={search()}
                onInput={(event) => setSearch(event.currentTarget.value)}
              />
            </label>
            <div class="mt-2 flex flex-wrap gap-1">
              <For each={[
                ['all', t('chatFilterAll')],
                ['web', t('chatFilterWeb')],
                ['telegram', t('chatFilterTelegram')],
                ['automation', t('chatFilterAutomation')],
              ] as const}>
                {([value, text]) => (
                  <button
                    type="button"
                    class={[
                      'rounded-full border px-2 py-0.5 text-[0.66rem] transition',
                      sourceFilter() === value
                        ? 'border-[var(--color-border-strong)] bg-white/[0.07] text-[var(--color-text-primary)]'
                        : 'border-transparent text-[var(--color-text-muted)] hover:bg-white/[0.04] hover:text-[var(--color-text-secondary)]',
                    ].join(' ')}
                    aria-pressed={sourceFilter() === value}
                    onClick={() => setSourceFilter(value)}
                  >
                    {text}
                  </button>
                )}
              </For>
            </div>
          </div>

          <nav class="min-h-0 flex-1 overflow-y-auto px-2 py-2" aria-label={t('chatSessions') as string}>
            <Show when={!visibleSessions().length}>
              <p class="px-3 text-xs leading-6 text-[var(--color-text-muted)]">
                {search().trim() ? (t('chatNoSessionsMatch') as string) : (t('chatEmptyList') as string)}
              </p>
            </Show>
            <For each={visibleSessions()}>
              {(session) => (
                <div class="relative mb-1">
                  <div
                    class={[
                      'flex items-center rounded-lg transition',
                      chat.active() === session.session ? 'bg-white/[0.08]' : 'hover:bg-white/[0.04]',
                    ].join(' ')}
                  >
                    <button
                      class="min-w-0 flex-1 px-2.5 py-2 text-left"
                      onClick={() => select(session.session)}
                      aria-current={chat.active() === session.session ? 'page' : undefined}
                      title={session.last_message_at || session.updated_at ? tf('chatLastActivity', {
                        time: formatDateTimeMs(session.last_message_at || session.updated_at || 0, false),
                      }) : undefined}
                    >
                      <div class="truncate text-[0.8rem] text-[var(--color-text-primary)]">
                        {label(session)}
                      </div>
                      <div class="mt-0.5 flex min-w-0 items-center gap-1.5 text-[0.64rem] text-[var(--color-text-muted)]">
                        <span class="rounded bg-white/[0.05] px-1 py-px">{sourceLabel(session.source)}</span>
                        <Show when={session.last_message_at || session.updated_at}>
                          <span class="truncate tabular-nums">
                            {formatDateTimeMs(session.last_message_at || session.updated_at || 0, false)}
                          </span>
                        </Show>
                        <Show when={session.pinned}>
                          <span title={t('chatPinned') as string}>📌</span>
                        </Show>
                        <Show when={session.run_state !== 'idle'}>
                          <LoaderCircle size={10} class="shrink-0 animate-spin text-[var(--color-accent-soft)]" />
                        </Show>
                      </div>
                    </button>
                    <DropdownMenu
                      open={menu() === session.session}
                      onOpenChange={(open) => setMenu(open ? session.session : '')}
                      placement="bottom-end"
                      gutter={4}
                      modal={false}
                    >
                      <DropdownMenu.Trigger
                        as={Button}
                        size="xs"
                        variant="ghost"
                        class="mr-1"
                        aria-label={t('chatActions') as string}
                      >
                        <MoreHorizontal size={16} />
                      </DropdownMenu.Trigger>
                      <DropdownMenu.Portal>
                        <DropdownMenu.Content class="z-50 min-w-36 rounded-lg border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] p-1 text-xs shadow-lg outline-none">
                          <DropdownMenu.Item
                            class="cursor-pointer rounded px-3 py-2 outline-none data-[highlighted]:bg-white/5"
                            onSelect={() => openDialog('rename', session)}
                          >
                            {t('chatRename')}
                          </DropdownMenu.Item>
                          <DropdownMenu.Item
                            class="cursor-pointer rounded px-3 py-2 outline-none data-[highlighted]:bg-white/5"
                            onSelect={() => void chat.pin(session.session, !session.pinned)
                              .catch((e) => setActionError(
                                mutationErrorText(e, t('chatActionFailed') as string),
                              ))}
                          >
                            {session.pinned ? t('chatUnpin') : t('chatPin')}
                          </DropdownMenu.Item>
                          <DropdownMenu.Item
                            class="cursor-pointer rounded px-3 py-2 text-red-400 outline-none data-[highlighted]:bg-white/5"
                            onSelect={() => openDialog('delete', session)}
                          >
                            {t('chatDelete')}
                          </DropdownMenu.Item>
                        </DropdownMenu.Content>
                      </DropdownMenu.Portal>
                    </DropdownMenu>
                  </div>
                </div>
              )}
            </For>
            <Show when={chat.more()}>
              <Button
                variant="ghost"
                size="sm"
                class="w-full"
                onClick={() => void chat.loadMore().catch((e) => setActionError(e.message))}
              >
                {t('chatMore')}
              </Button>
            </Show>
          </nav>
        </aside>
      </Show>

      <main class="flex min-w-0 flex-1 flex-col">
        <header class="chat-flow flex h-14 shrink-0 items-center gap-2 border-b border-[var(--color-border-subtle)] px-3 sm:px-4">
          <Show when={!sidebar()}>
            <Button
              variant="ghost"
              size="xs"
              aria-label={t('chatSessions') as string}
              onClick={() => setSidebar(true)}
            >
              <PanelLeft size={18} />
            </Button>
          </Show>
          <div class="min-w-0 flex-1">
            <h2 class="m-0 truncate text-sm font-medium">{label(chat.session())}</h2>
            <div class="flex min-w-0 items-center gap-1.5 text-[0.66rem] text-[var(--color-text-muted)]">
              <Show when={chat.session()}>
                <span class="rounded bg-white/[0.04] px-1 py-px">{sourceLabel(chat.session()!.source)}</span>
              </Show>
            </div>
          </div>
          <Show when={!chat.online()}>
            <span class="text-xs text-[var(--color-orange)]">{t('chatDisconnected')}</span>
          </Show>
          <div class="relative" ref={modelRef}>
            <button
              type="button"
              class="chat-model-button inline-flex max-w-[15rem] items-center gap-1.5 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] px-2 py-1 text-[0.7rem] text-[var(--color-text-secondary)] transition hover:bg-white/[0.04]"
              aria-haspopup="dialog"
              aria-expanded={modelOpen()}
              disabled={modelLocked()}
              title={modelLocked() ? (t('chatModelBusy') as string) : undefined}
              onClick={openModelMenu}
            >
              <span class="truncate font-mono">{currentModel() || savedModel() || '—'}</span>
            </button>
            <Show when={modelOpen()}>
              <div
                class="chat-model-menu absolute right-0 top-full z-50 mt-2 w-80 rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] p-3 shadow-[0_18px_48px_rgba(0,0,0,0.45)]"
                role="dialog"
                aria-label={t('chatModelSettings') as string}
              >
                <div class="text-[0.72rem] font-semibold text-[var(--color-text-primary)]">
                  {t('chatModelSettings')}
                </div>
                <p class="m-0 mt-1 text-[0.68rem] leading-snug text-[var(--color-text-muted)]">
                  {t('chatModelGlobalNote')}
                </p>
                <div class="mt-2 grid grid-cols-2 gap-x-2 gap-y-1 text-[0.68rem]">
                  <div class="text-[var(--color-text-muted)]">{t('chatProvider')}</div>
                  <div class="truncate text-[var(--color-text-secondary)]">{provider()}</div>
                  <div class="text-[var(--color-text-muted)]">{t('chatReasoning')}</div>
                  <div class="truncate text-[var(--color-text-secondary)]">{reasoning()}</div>
                  <div class="text-[var(--color-text-muted)]">{t('chatModelActive')}</div>
                  <div class="truncate font-mono text-[var(--color-text-secondary)]">{currentModel() || '—'}</div>
                  <div class="text-[var(--color-text-muted)]">{t('chatModelSaved')}</div>
                  <div class="truncate font-mono text-[var(--color-text-secondary)]">{savedModel() || '—'}</div>
                </div>
                <input
                  class="mt-2 w-full py-1.5 text-[0.78rem]"
                  aria-label={t('topbarModel') as string}
                  value={modelDraft()}
                  onInput={(event) => setModelDraft(event.currentTarget.value)}
                  onKeyDown={(event) => {
                    if (event.key === 'Enter') void applyModel();
                  }}
                />
                <Show when={modelError()}>
                  <p role="alert" class="m-0 mt-1 text-[0.7rem] text-[var(--color-danger)]">
                    {modelError()}
                  </p>
                </Show>
                <div class="mt-2 flex justify-end gap-2">
                  <Button size="xs" variant="ghost" onClick={() => setModelOpen(false)}>
                    {t('automationsCancel')}
                  </Button>
                  <Button
                    size="xs"
                    variant="primary"
                    disabled={modelSaving() || modelLocked()}
                    onClick={() => void applyModel()}
                  >
                    {modelSaving() ? '…' : t('chatModelApply')}
                  </Button>
                </div>
              </div>
            </Show>
          </div>
        </header>

        <div
          ref={messagesEl}
          class="chat-flow min-h-0 flex-1 overflow-y-auto px-4 py-6 sm:px-8"
          onScroll={() => {
            if (messagesEl) chat.scroll(messagesEl.scrollTop);
          }}
        >
          <div class="mx-auto flex min-h-full chat-message-column flex-col gap-6">
            <Show when={chat.thread().more}>
              <Button variant="ghost" size="sm" class="mx-auto" disabled={chat.thread().loading} onClick={() => void older()}>
                {t('chatEarlier')}
              </Button>
            </Show>
            <Show when={chat.thread().loading && !chat.thread().loaded}>
              <div class="flex items-center gap-2 text-sm text-[var(--color-text-muted)]">
                <LoaderCircle size={15} class="animate-spin" />
                {t('chatLoading')}
              </div>
            </Show>
            <Show when={!chat.thread().loading && !chat.thread().messages.length && !pending()}>
              <div class="my-auto flex flex-col items-center gap-3 py-16 text-center">
                <MessageSquare size={28} class="text-[var(--color-text-muted)]" />
                <h3 class="m-0 text-xl font-medium">{t('chatWelcome')}</h3>
                <p class="m-0 text-sm text-[var(--color-text-muted)]">{t('chatWelcomeHint')}</p>
              </div>
            </Show>
            <For each={chat.thread().messages}>
              {(message) => {
                const note = parseSystemNote(message.text);
                return (
                  <Show
                    when={note}
                    fallback={
                      <ChatMessage
                        message={message}
                        isLastAssistant={message.seq === lastAssistantSeq()}
                        busy={busy() || !chat.online()}
                        onCopy={(text) => void copyText(text)}
                        onCopyCode={(code) => void copyText(code)}
                        onRetry={(item) => void retryMessage(item)}
                        onContinue={() => void continueMessage()}
                      />
                    }
                  >
                    <SystemNotice note={note!} timestamp={message.ts_ms} />
                  </Show>
                );
              }}
            </For>
            <Show when={pending() && pending()?.state !== 'accepted'}>
              <div class="rounded-lg border border-[var(--color-border-subtle)] px-3 py-2 text-xs text-[var(--color-text-muted)]">
                <span>
                  {pending()?.state === 'sending' ? t('chatSending') : pending()?.state === 'failed' ? t('chatUnknown') : t('chatAccepted')}
                </span>
                <Show when={pending()?.state === 'failed'}>
                  <Button size="xs" variant="ghost" onClick={() => void sendMessage(true)} disabled={!canSend()}>
                    {t('chatRetry')}
                  </Button>
                </Show>
              </div>
            </Show>
            <Show when={chat.thread().delivery === 'failed'}>
              <p role="alert" class="m-0 text-xs text-[var(--color-orange)]">
                {t('chatDeliveryFailed')}
              </p>
            </Show>
            <Show when={chat.thread().error || actionError() || chat.error()}>
              <div role="alert" class="flex items-center gap-2 rounded-lg bg-[rgba(248,113,113,0.08)] px-3 py-2 text-xs text-[var(--color-danger)]">
                <span class="min-w-0 flex-1 break-words">
                  {chat.thread().error || actionError() || chat.error()}
                </span>
                <Button variant="ghost" size="xs" onClick={() => void chat.refresh()}>
                  {t('chatRetry')}
                </Button>
              </div>
            </Show>
          </div>
        </div>

        <Show when={newMessages()}>
          <Button variant="secondary" size="sm" class="mx-auto mb-2" onClick={bottom}>
            {t('chatNewMessages')}
          </Button>
        </Show>

        <Show when={draftResult()}>
          <div class="mx-auto mb-1 w-full chat-column px-4 text-[0.72rem] text-[var(--color-green)] sm:px-8">
            {draftResult()}
          </div>
        </Show>
        <Show when={drafts().length > 0}>
          <div class="mx-auto w-full chat-column shrink-0 px-4 pb-1 sm:px-8">
            <AutomationDraftCards
              drafts={drafts()}
              busyId={draftBusyId()}
              feedback={draftFeedback()}
              nextRuns={nextRuns()}
              onConfirm={(draft) => void actOnDraft(draft, 'confirm')}
              onCancel={(draft) => void actOnDraft(draft, 'cancel')}
            />
          </div>
        </Show>
        <Show when={cancelNotice()}>
          <div class="mx-auto w-full chat-column px-4 text-[0.72rem] text-[var(--color-text-muted)] sm:px-8">
            {cancelNotice()}
          </div>
        </Show>
        <ChatProgress
          queued={queued()}
          running={running()}
          cancelling={cancelling()}
          progress={chat.thread().progress}
          elapsedMs={elapsed()}
          model={currentModel()}
        />
        <ChatComposer
          draft={chat.thread().draft}
          files={chat.thread().files}
          meta={attachmentMeta()}
          status={imageStatus()}
          online={chat.online()}
          canSend={canSend()}
          running={running()}
          queued={queued()}
          cancelling={cancelling()}
          uploading={uploading()}
          error={actionError()}
          onDraft={(value) => chat.draft(value)}
          onSend={() => void sendMessage()}
          onStop={() => void stop()}
          onFiles={(files) => void uploadMany(files)}
          onRemove={removeAttachment}
        />
      </main>

      <Modal
        open={!!dialog()}
        onClose={() => {
          if (!saving()) setDialog(undefined);
        }}
        title={dialog()?.kind === 'rename' ? (t('chatRename') as string) : (t('chatDelete') as string)}
        widthClass="w-full max-w-md"
        actions={
          <>
            <Button onClick={() => setDialog(undefined)} disabled={saving()}>
              {t('chatCancel')}
            </Button>
            <Button
              variant={dialog()?.kind === 'delete' ? 'danger-ghost' : 'primary'}
              disabled={saving() || (dialog()?.kind === 'rename' && !title().trim())}
              onClick={() => void commit()}
            >
              {dialog()?.kind === 'rename' ? t('chatSave') : t('chatDelete')}
            </Button>
          </>
        }
      >
        <div class="px-5 py-3">
          <Show
            when={dialog()?.kind === 'rename'}
            fallback={<p class="m-0 text-sm leading-6">{t('chatDeleteHint')}</p>}
          >
            <input
              aria-label={t('chatTitle') as string}
              class="w-full rounded border border-[var(--color-border-strong)] bg-transparent p-2 text-sm"
              value={title()}
              onInput={(event) => setTitle(event.currentTarget.value)}
            />
          </Show>
          <Show when={actionError()}>
            <p role="alert" class="m-0 mt-1 text-xs text-[var(--color-danger)]">{actionError()}</p>
          </Show>
        </div>
      </Modal>
    </div>
  );
};
