import { createEffect, createSignal, on, onCleanup } from 'solid-js';
import { createStore } from 'solid-js/store';
import { cancelWebimRequest, createWebimSession, deleteWebimSession, fetchWebimHistory, fetchWebimProgress, fetchWebimSession, fetchWebimSessions, renameWebimSession, setWebimSessionPinned, sendWebimMessage, webimWebSocketUrl, type WebImMessage, type WebImProgress, type WebImSession } from '../api/client';
import { MutationOutcomeError } from '../api/mutation';
import { t } from '../i18n';
import { mutationErrorText } from '../utils/mutation';
import { splitWebimAttachments } from '../utils/webimAttachments';

type Thread = { messages: WebImMessage[]; draft: string; files: string[]; before: number; more: boolean; loading: boolean; scroll: number; loaded: boolean; error: string; pending?: { id: string; text: string; files: string[]; state: 'sending' | 'accepted' | 'failed'; afterSeq?: number }; run: WebImSession['run_state']; delivery: string; runStartedAt: number; progress: WebImProgress | null; cancelling: boolean };
const emptyThread = (): Thread => ({ messages: [], draft: '', files: [], before: 0, more: false, loading: false, scroll: -1, loaded: false, error: '', run: 'idle', delivery: '', runStartedAt: 0, progress: null, cancelling: false });
const STORAGE_KEY = 'esp-claw-active-session';
const DRAFT_KEY = (id: string) => `esp-claw-draft-${id}`;
const sleep = (ms: number) => new Promise((resolve) => setTimeout(resolve, ms));

function webimSendError(error: unknown): string {
  // A lost send response is reconciled before it reaches this mapping; report
  // the explicit applied/not-applied/unknown wording instead of a raw code.
  if (error instanceof MutationOutcomeError) {
    return mutationErrorText(error, t('chatActionFailed') as string);
  }
  const message = error instanceof Error ? error.message : String(error);
  switch (message) {
    case 'attachment_invalid': return t('chatAttachmentInvalid') as string;
    case 'attachment_not_found': return t('chatAttachmentMissing') as string;
    case 'attachment_too_large': return t('chatAttachmentBatchTooLarge') as string;
    case 'attachment_unsupported': return t('chatAttachmentUnsupported') as string;
    case 'attachment_vision_unavailable': return t('chatAttachmentVisionUnavailable') as string;
    case 'attachment_busy': return t('chatAttachmentBusy') as string;
    case 'attachment_failed': return t('chatAttachmentFailed') as string;
    default: return message;
  }
}

export function createWebChat(routeActive: () => boolean) {
  const [sessions, setSessions] = createSignal<WebImSession[]>([]);
  const [active, setActive] = createSignal('');
  const [source, setSource] = createSignal('all');
  const [more, setMore] = createSignal(false);
  const [online, setOnline] = createSignal(true);
  const [error, setError] = createSignal('');
  const [threads, setThreads] = createStore<Record<string, Thread>>({ '': emptyThread() });
  let cursor = 0, boot = '', disposed = false, refreshing = false, creating = false;
  let listGeneration = 0;
  let selectionRevision = 0;
  let socket: WebSocket | undefined;
  const generations = new Map<string, number>();
  const thread = (): Thread => threads[active()] ?? threads['']!;
  const session = () => sessions().find(s => s.session === active());
  const ensure = (id: string) => { if (!threads[id]) setThreads(id, emptyThread()); };
  /** Newest history record observed locally; a reconciliation readback must
   *  find the accepted user record above it to attribute it to this send. */
  const lastHistorySeq = (id: string) =>
    (threads[id]?.messages ?? []).reduce(
      (max, message) => (Number.isFinite(message.seq) ? Math.max(max, message.seq) : max),
      0,
    );
  const remember = (id: string) => { try { localStorage.setItem(STORAGE_KEY, id); } catch { /* Storage can be disabled. */ } };
  const rememberDraft = (id: string, value: string) => {
    if (!id) return;
    try {
      if (value) localStorage.setItem(DRAFT_KEY(id), value);
      else localStorage.removeItem(DRAFT_KEY(id));
    } catch { /* Storage can be disabled. */ }
  };
  const savedDraft = (id: string) => {
    if (!id) return '';
    try { return localStorage.getItem(DRAFT_KEY(id)) ?? ''; } catch { return ''; }
  };
  const checkBoot = (next: string) => {
    // A reconciled receipt may predate this firmware or omit the boot id; a
    // missing id is not evidence that the device restarted.
    if (!next) return;
    if (boot && boot !== next) {
      for (const id of Object.keys(threads)) {
        const pending = threads[id]!.pending;
        setThreads(id, { messages: [], loaded: false, loading: false, run: 'idle', more: false, pending: pending ? { ...pending, state: 'failed' } : undefined });
        generations.set(id, (generations.get(id) ?? 0) + 1);
      }
      setError(t('chatRestarted') as string);
    }
    boot = next;
  };
  const list = async (append = false) => {
    if (!routeActive() || disposed) return;
    const generation = ++listGeneration;
    const page = await fetchWebimSessions(source(), append ? cursor : 0);
    if (disposed || generation !== listGeneration) return;
    checkBoot(page.boot_id);
    cursor = page.next_cursor; setMore(page.has_more);
    const old = sessions();
    const retained = !append && !page.has_more ? old.filter(s => source() !== 'all' && s.source !== source() || s.session === active() && !threads[s.session]?.loaded) : old;
    const merged = new Map(retained.map(s => [s.session, s]));
    page.items.forEach(s => merged.set(s.session, s));
    setSessions([...merged.values()].sort((a, b) => b.activity_order - a.activity_order || a.session.localeCompare(b.session)));
    setOnline(true); setError('');
  };
  const load = async (id: string, older = false) => {
    if (!id || disposed || !routeActive()) return;
    ensure(id);
    if (threads[id]!.loading) return;
    const generation = (generations.get(id) ?? 0) + 1;
    generations.set(id, generation);
    setThreads(id, { loading: true });
    try {
      const page = await fetchWebimHistory(id, older ? threads[id]!.before : 0);
      if (disposed || generations.get(id) !== generation) return;
      checkBoot(page.boot_id);
      const messages = new Map(threads[id]!.messages.map(m => [m.seq, m]));
      page.messages.forEach(m => messages.set(m.seq, m));
      const pending = threads[id]!.pending;
      setThreads(id, {
        messages: [...messages.values()].filter(m => m.seq <= page.total).sort((a, b) => a.seq - b.seq),
        loaded: true, loading: false, error: '', run: page.run_state, delivery: page.delivery_state ?? '',
        ...(older || !threads[id]!.loaded ? { before: page.next_before, more: page.has_more } : {}),
        pending: pending?.state === 'accepted' && page.run_state === 'idle' ? undefined : pending,
        ...(page.run_state === 'idle'
          ? { runStartedAt: 0, progress: null, cancelling: false }
          : { runStartedAt: threads[id]!.runStartedAt || Date.now() }),
      });
      setOnline(true);
    } catch (e) {
      if (!disposed && generations.get(id) === generation) {
        const message = (e as Error).message;
        setThreads(id, { loading: false, error: message });
        if (message.includes('session_not_found')) {
          setSessions(prev => prev.filter(s => s.session !== id));
          if (active() === id) {
            const next = sessions()[0]?.session ?? '';
            ensure(next); setActive(next); remember(next); void load(next);
          }
        }
      }
    }
  };
  const select = async (id: string) => {
    ++selectionRevision;
    ensure(id); setActive(id); remember(id);
    if (!threads[id]!.draft) {
      const saved = savedDraft(id);
      if (saved) setThreads(id, 'draft', saved);
    }
    await load(id);
  };
  const fresh = () => { ++selectionRevision; setActive(''); remember(''); };
  const refresh = async () => {
    if (refreshing || disposed || !routeActive()) return;
    refreshing = true;
    try { await list(); await load(active()); }
    catch (e) { if (!disposed) { setOnline(false); setError((e as Error).message); } }
    finally { refreshing = false; }
  };
  const send = async (retry = false) => {
    let id = active();
    if (retry && !thread().pending) return;
    if (creating || thread().pending?.state === 'sending') return;
    const draft = thread();
    const text = retry ? draft.pending?.text ?? '' : draft.draft.trim();
    const files = retry ? draft.pending?.files ?? [] : [...draft.files];
    if (!text && !files.length) return;
    const messageId = retry ? draft.pending!.id : globalThis.crypto?.randomUUID?.() ?? `w-${Date.now()}-${Math.random().toString(36).slice(2)}`;
    // A retry reuses the same client message id and the boundary observed
    // before the first attempt, so an accepted earlier attempt stays
    // attributable and the backend duplicate check remains authoritative.
    let afterSeq = retry ? draft.pending?.afterSeq : undefined;
    try {
      if (!id) {
        creating = true;
        const created = await createWebimSession();
        if (disposed) return;
        id = created.session;
        setThreads(id, { ...emptyThread(), draft: text, files });
        setThreads('', emptyThread());
        setSessions(prev => [created, ...prev]);
        if (active() === '') { setActive(id); remember(id); }
      }
      if (afterSeq === undefined) afterSeq = lastHistorySeq(id);
      generations.set(id, (generations.get(id) ?? 0) + 1);
      rememberDraft(id, '');
      setThreads(id, { loading: false, draft: '', files: [], error: '', pending: { id: messageId, text, files, state: 'sending', afterSeq }, runStartedAt: Date.now(), progress: null, cancelling: false });
      const receipt = await sendWebimMessage(id, messageId, text, files, { afterSeq });
      if (disposed) return;
      checkBoot(receipt.boot_id);
      setThreads(id, { run: 'queued', pending: { id: messageId, text, files, state: 'accepted', afterSeq }, runStartedAt: Date.now() });
      await load(id);
    } catch (e) {
      if (!disposed) { ensure(id); setThreads(id, { ...(!threads[id]!.draft ? { draft: text, files } : {}), error: webimSendError(e), pending: { id: messageId, text, files, state: 'failed', afterSeq } }); }
    } finally { creating = false; }
  };
  const rename = async (id: string, title: string) => {
    const updated = await renameWebimSession(id, title);
    if (!disposed) setSessions(prev => prev.map(s => s.session === id ? updated : s));
  };
  const pin = async (id: string, pinned: boolean) => {
    const updated = await setWebimSessionPinned(id, pinned);
    if (!disposed) setSessions(prev => prev.map(s => s.session === id ? updated : s));
  };
  const remove = async (id: string) => {
    await deleteWebimSession(id);
    if (disposed) return;
    generations.set(id, (generations.get(id) ?? 0) + 1);
    rememberDraft(id, '');
    setThreads(id, emptyThread());
    setSessions(prev => prev.filter(s => s.session !== id));
    if (active() === id) await select(sessions()[0]?.session ?? '');
    await list();
  };
  const connect = () => {
    if (disposed || !routeActive() || (socket && socket.readyState < WebSocket.CLOSING)) return;
    socket = new WebSocket(webimWebSocketUrl());
    socket.onopen = () => { socket?.send(JSON.stringify({ type: 'subscribe', scope: 'webim' })); void refresh(); };
    socket.onmessage = () => void refresh();
    socket.onerror = () => socket?.close();
  };
  const start = async () => {
    const revision = selectionRevision;
    const canRestore = () => !disposed && routeActive() && revision === selectionRevision &&
      !threads['']!.draft && !threads['']!.files.length;
    try {
      await list();
      if (!canRestore()) return;
      let saved = '';
      try { saved = localStorage.getItem(STORAGE_KEY) ?? ''; } catch { /* Optional preference. */ }
      if (saved && !sessions().some(s => s.session === saved)) {
        try {
          const found = await fetchWebimSession(saved);
          if (!canRestore()) return;
          setSessions(prev => [...prev, found]);
        }
        catch { saved = ''; }
      }
      if (canRestore()) await select(saved || sessions()[0]?.session || '');
      connect();
    } catch (e) { setError((e as Error).message); setOnline(false); }
  };
  const replay = async (text: string) => {
    let id = active();
    if (!id || disposed || runningBlocked()) return;
    const messageId = globalThis.crypto?.randomUUID?.() ?? `w-${Date.now()}-${Math.random().toString(36).slice(2)}`;
    const attachment = splitWebimAttachments(text);
    setThreads(id, {
      error: '',
      pending: { id: messageId, text: attachment.text, files: attachment.files, state: 'sending' },
      runStartedAt: Date.now(),
      progress: null,
      cancelling: false,
    });
    try {
      const receipt = await sendWebimMessage(id, messageId, attachment.text, attachment.files, {
        afterSeq: lastHistorySeq(id),
      });
      if (disposed) return;
      checkBoot(receipt.boot_id);
      setThreads(id, { run: 'queued', pending: { id: messageId, text: attachment.text, files: attachment.files, state: 'accepted' } });
      await load(id);
    } catch (e) {
      if (!disposed) setThreads(id, { error: webimSendError(e), pending: undefined });
    }
  };
  const runningBlocked = () => thread().run !== 'idle' || thread().pending?.state === 'sending';
  const refreshProgress = async () => {
    if (disposed || !routeActive()) return;
    const id = active();
    const current = thread();
    if (!id || current.run !== 'running' || current.cancelling) {
      if (id && current.progress) setThreads(id, 'progress', null);
      return;
    }
    try {
      const progress = await fetchWebimProgress(id);
      if (!disposed && active() === id && threads[id]?.run === 'running') {
        setThreads(id, 'progress', progress);
      }
    } catch {
      /* Progress is diagnostic; keep the last known stage. */
    }
  };
  const cancel = async () => {
    const id = active();
    if (!id || disposed || thread().run === 'idle' || thread().cancelling) return false;
    setThreads(id, 'cancelling', true);
    try {
      await cancelWebimRequest(id);
    } catch (e) {
      if (!disposed) {
        setThreads(id, {
          error: mutationErrorText(e, t('chatActionFailed') as string),
          cancelling: false,
        });
      }
      return false;
    }
    const deadline = Date.now() + 15000;
    while (!disposed && routeActive() && Date.now() < deadline) {
      await load(id);
      if (threads[id]?.run === 'idle') return true;
      await sleep(400);
    }
    if (!disposed) setThreads(id, 'cancelling', false);
    return false;
  };

  createEffect(on(routeActive, (visible, wasVisible) => {
    if (!visible) return;
    if (wasVisible === false) {
      connect();
      void refresh();
    }
    const timer = setInterval(() => { connect(); void refresh(); }, 4000);
    const focus = () => void refresh();
    window.addEventListener('focus', focus);
    onCleanup(() => {
      clearInterval(timer);
      window.removeEventListener('focus', focus);
      if (socket) {
        socket.onopen = socket.onmessage = socket.onerror = null;
        socket.close();
        socket = undefined;
      }
    });
  }));
  onCleanup(() => { disposed = true; });
  return { sessions, active, source, more, online, error, thread, session, threads, start, select, fresh, send, replay, cancel, refreshProgress, rename, pin, remove, load, refresh,
    loadMore: () => list(true),
    filter: async (value: string) => { setSource(value); await list(); },
    draft: (value: string) => {
      setThreads(active(), 'draft', value);
      rememberDraft(active(), value);
    },
    files: (id: string, values: string[]) => { ensure(id); setThreads(id, 'files', values); },
    scroll: (value: number) => setThreads(active(), 'scroll', value),
  };
}
