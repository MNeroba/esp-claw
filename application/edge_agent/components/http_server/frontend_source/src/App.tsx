import { createEffect, createMemo, createSignal, lazy, on, onCleanup, onMount, Show, Suspense } from 'solid-js';
import type { Component, ParentComponent } from 'solid-js';

import {
  createAdminPassword,
  fetchAuthStatus,
  fetchStatus,
  HttpError,
  loginAdmin,
  logoutAdmin,
  restartDevice,
} from './api/client';
import { Layout } from './components/layout/Layout';
import { DeveloperSection } from './components/layout/DeveloperSection';
import { AuthPage } from './pages/AuthPage';
import { LEAF_IDS } from './components/layout/Sidebar';
import { RestartOverlay, type RestartOverlayState } from './components/system/RestartOverlay';
import { ConnectionOverlay } from './components/system/ConnectionOverlay';
import { Button } from './components/ui/Button';
import { Banner } from './components/ui/Banner';
import { ToastViewport } from './components/ui/ToastViewport';
import { ConfirmDialogHost } from './components/ui/ConfirmDialog';
import { t } from './i18n';
import { confirmDiscardDrafts, confirmTabSwitch, isDirty, RouteActiveContext, type TabId } from './state/dirty';
import {
  appStatus,
  applyStatusSnapshot,
  configGeneration,
  configSyncError,
  deviceConnected,
  invalidateConfig,
  reloadCapabilities,
  reloadLuaModules,
  reloadStatus,
  retryConfigSync,
} from './state/config';
import { pushToast } from './state/toast';
import {
  clearRestartIntent,
  rememberRestartIntent,
  restartIntentState,
} from './state/restartIntent';
import {
  pollRestartLifetime,
  RESTART_COOLDOWN_MS,
  RESTART_DEADLINE_MS,
  type RestartPollFailure,
  type RestartPollOutcome,
} from './utils/restartPoll';
import { resumePendingRestart } from './utils/restartResume';

const StatusPage = lazy(() =>
  import('./pages/StatusPage').then((mod) => ({ default: mod.StatusPage })),
);
const BasicPage = lazy(() =>
  import('./pages/BasicPage').then((mod) => ({ default: mod.BasicPage })),
);
const SystemPage = lazy(() =>
  import('./pages/SystemPage').then((mod) => ({ default: mod.SystemPage })),
);
const WebReqPage = lazy(() =>
  import('./pages/WebReqPage').then((mod) => ({ default: mod.WebReqPage })),
);
const MemoryPage = lazy(() =>
  import('./pages/MemoryPage').then((mod) => ({ default: mod.MemoryPage })),
);
const LlmPage = lazy(() => import('./pages/LlmPage').then((mod) => ({ default: mod.LlmPage })));
const ImPage = lazy(() => import('./pages/ImPage').then((mod) => ({ default: mod.ImPage })));
const CapabilitiesPage = lazy(() =>
  import('./pages/CapabilitiesPage').then((mod) => ({ default: mod.CapabilitiesPage })),
);
const SkillsPage = lazy(() =>
  import('./pages/SkillsPage').then((mod) => ({ default: mod.SkillsPage })),
);
const SkillsCatalogPage = lazy(() =>
  import('./pages/SkillsCatalogPage').then((mod) => ({ default: mod.SkillsCatalogPage })),
);
const FilesPage = lazy(() =>
  import('./pages/FilesPage').then((mod) => ({ default: mod.FilesPage })),
);
const AutomationsPage = lazy(() =>
  import('./pages/AutomationsPage').then((mod) => ({ default: mod.AutomationsPage })),
);
const WebImPage = lazy(() =>
  import('./pages/WebImPage').then((mod) => ({ default: mod.WebImPage })),
);
const SetupWizardPage = lazy(() =>
  import('./pages/SetupWizardPage').then((mod) => ({ default: mod.SetupWizardPage })),
);

type RouteId = TabId | 'start';
type RestartRequestOptions = {
  targetTab?: TabId;
  reloadOnSuccess?: boolean;
};

const ROUTE_STORAGE_KEY = 'esp-claw-last-route';
const ROUTE_ALIASES: Record<string, TabId> = {
  search: 'webreq',
  chat: 'webim',
  tools: 'capabilities',
  settings: 'basic',
  lua: 'skills',
  agent: 'webim',
  device: 'status',
  network: 'basic',
  'ai-models': 'llm',
  telegram: 'im',
  developer: 'capabilities',
};

function readStoredTab(): TabId | null {
  try {
    const value = localStorage.getItem(ROUTE_STORAGE_KEY);
    return value && LEAF_IDS.includes(value as TabId) ? (value as TabId) : null;
  } catch {
    return null;
  }
}

function readTabFromHash(): RouteId {
  const hash = window.location.hash.replace(/^#\/?/, '');
  if (hash === 'start') return 'start';
  const alias = Object.hasOwn(ROUTE_ALIASES, hash) ? ROUTE_ALIASES[hash] : undefined;
  if (alias) return alias;
  if (LEAF_IDS.includes(hash as TabId)) return hash as TabId;
  // No explicit route: reopen the last page, otherwise start in Chat for a
  // configured device. The Setup Wizard keeps `#start` as an explicit route.
  return readStoredTab() ?? 'webim';
}

// A dirty editor remains owned by its mounted page until Save, Discard or session end.
const DraftPage: ParentComponent<{ tab: TabId; active: boolean }> = props => (
  <Show when={props.active || isDirty(props.tab)}>
    <div hidden={!props.active} class={props.tab === 'webim' ? 'h-full' : undefined}>
      <RouteActiveContext.Provider value={() => props.active}>
        {props.children}
      </RouteActiveContext.Provider>
    </div>
  </Show>
);

const App: Component = () => {
  const statusReady = createMemo(() => appStatus() !== null);
  const [authReady, setAuthReady] = createSignal(false);
  const [authConfigured, setAuthConfigured] = createSignal(false);
  const [authAuthenticated, setAuthAuthenticated] = createSignal(false);
  const [authBusy, setAuthBusy] = createSignal(false);
  const [authError, setAuthError] = createSignal('');
  const [currentTab, setCurrentTab] = createSignal<RouteId>(readTabFromHash());
  const [restartOverlay, setRestartOverlay] = createSignal<RestartOverlayState>({
    open: false,
    phase: 'requesting',
    error: null,
  });
  let restartTimer: ReturnType<typeof setTimeout> | null = null;
  let restartController: AbortController | null = null;
  let restartResumeController: AbortController | null = null;
  let restartResumeActive = false;
  let restartStartedAt = 0;
  let restartTarget: TabId | null = null;
  let restartReloadOnSuccess = false;
  let restartActive = false;
  let restartPreviousBootId: string | null = null;
  let authRevision = 0;
  let navigationRevision = 0;
  let routePosition: number = history.state?.espClawPosition ?? 0;

  const closeSession = () => {
    const wasAuthenticated = authAuthenticated();
    setAuthAuthenticated(false);
    if (wasAuthenticated) invalidateConfig();
  };

  const refreshAuthStatus = async () => {
    const revision = ++authRevision;
    try {
      const state = await fetchAuthStatus();
      if (revision !== authRevision) return null;
      setAuthConfigured(state.configured);
      if (state.authenticated) setAuthAuthenticated(true);
      else closeSession();
      setAuthReady(true);
      setAuthError('');
      return state;
    } catch (error) {
      if (revision !== authRevision) return null;
      setAuthReady(true);
      setAuthError((error as Error).message || (t('authUnavailable') as string));
      return null;
    }
  };

  const handleAuthSubmit = async (password: string, confirmation: string) => {
    setAuthBusy(true);
    setAuthError('');
    try {
      if (!authConfigured()) {
        await createAdminPassword(password, confirmation);
        const state = await refreshAuthStatus();
        if (!state?.configured) throw new Error(t('authSetupFailed') as string);
        if (!state.authenticated) throw new Error(t('authLoginFailed') as string);
        await reloadStatus();
        return;
      }
      await loginAdmin(password);
      const state = await refreshAuthStatus();
      if (!state?.authenticated) throw new Error(t('authLoginFailed') as string);
      await reloadStatus();
    } catch (error) {
      setAuthError((error as Error).message || (t('authLoginFailed') as string));
    } finally {
      setAuthBusy(false);
      // A restart that was paused for an expired session resumes automatically
      // once the new administrator session is usable. The intent itself has a
      // single-consumption deadline, so this is safe to call on every login.
      if (authAuthenticated()) void resumeRestartAfterLogin();
    }
  };

  const handleLogout = async () => {
    if (!(await confirmDiscardDrafts())) return;
    try {
      await logoutAdmin();
      ++authRevision;
      // An explicit sign-out abandons the verified session, so a pending
      // restart intent must not surprise the user after a later login.
      clearRestartIntent();
      closeSession();
      setAuthError('');
    } catch (error) {
      pushToast((error as Error).message, 'error');
    }
  };

  const clearRestartFlow = () => {
    restartActive = false;
    if (restartTimer) {
      clearTimeout(restartTimer);
      restartTimer = null;
    }
    restartController?.abort();
    restartController = null;
    restartResumeController?.abort();
    restartResumeController = null;
    restartReloadOnSuccess = false;
    restartPreviousBootId = null;
    restartTarget = null;
  };

  const closeRestartOverlay = () => {
    clearRestartIntent();
    clearRestartFlow();
    setRestartOverlay({ open: false, phase: 'requesting', error: null });
  };

  type ExpiredSessionIntent = {
    previousBootId: string;
    deadlineAt: number;
    targetTab: TabId | null;
  };

  /**
   * The device drops RAM-only admin sessions on reboot, so a 401 is terminal
   * for this verification attempt. When the restart poll (not the POST itself)
   * was interrupted, keep a bounded intent so a later sign-in can resume
   * verification without replaying `POST /api/restart`.
   */
  const stopForExpiredSession = (pending?: ExpiredSessionIntent) => {
    if (pending) rememberRestartIntent(pending);
    clearRestartFlow();
    setRestartOverlay({ open: false, phase: 'requesting', error: null });
    pushToast(t('restartOverlayAuthRequired') as string, 'error', 8000);
    void refreshAuthStatus();
  };

  const restartTimeoutError = (lastFailure: RestartPollFailure | null): string => {
    if (lastFailure?.kind === 'old-lifetime') return t('restartOverlayOldServer') as string;
    if (lastFailure?.kind === 'missing-boot-id' || lastFailure?.kind === 'malformed-status') {
      return t('restartOverlayStatusUnusable') as string;
    }
    return t('restartOverlayTimeout') as string;
  };

  const setRouteHash = (tab: RouteId, replace: boolean) => {
    const state = { ...history.state, espClawPosition: routePosition };
    if (replace) history.replaceState(state, '', '#' + tab);
    else history.pushState(state, '', '#' + tab);
    setCurrentTab(tab);
  };

  const allowNavigation = async (next: RouteId) => {
    const source = currentTab();
    if (source === next) return true;
    const revision = ++navigationRevision;
    const allowed = next === 'start'
      ? await confirmDiscardDrafts()
      : source === 'start' || await confirmTabSwitch(source);
    return allowed && revision === navigationRevision;
  };

  const handleSelectTab = async (next: TabId) => {
    if (next === currentTab()) return true;
    if (!(await allowNavigation(next))) return false;
    ++routePosition;
    setRouteHash(next, false);
    return true;
  };

  const onHashChange = async () => {
    const next = readTabFromHash();
    // Internal entries carry an index so cancelling Back/Forward can return to
    // the original entry without pushing duplicates or destroying Forward.
    const nextPosition: number = history.state?.espClawPosition ?? routePosition + 1;
    const hash = window.location.hash;
    if (next !== currentTab() && !(await allowNavigation(next))) {
      if (window.location.hash === hash) {
        const delta = routePosition - nextPosition;
        if (delta) history.go(delta);
        else setRouteHash(currentTab(), true);
      }
      return;
    }
    if (window.location.hash !== hash) return;
    routePosition = nextPosition;
    setRouteHash(next, true);
  };

  onMount(() => {
    setRouteHash(currentTab(), true);
    window.addEventListener('hashchange', onHashChange);
    let polling = false;
    const poll = async () => {
      if (document.hidden || polling || authBusy()) return;
      polling = true;
      try {
        const auth = await refreshAuthStatus();
        if (auth?.authenticated) {
          // The restart flow owns status reads while it is verifying a new
          // lifetime; a concurrent background snapshot could still describe
          // the old boot and undo a just-confirmed restart. Normal polling
          // resumes as soon as the flow ends.
          if (!restartActive && !restartResumeActive) {
            await reloadStatus().catch(() => undefined);
          }
          // Also covers a session restored outside this tab's sign-in form.
          // The consume-once intent makes this a no-op on ordinary polls.
          void resumeRestartAfterLogin();
        }
      } finally {
        polling = false;
      }
    };
    void poll();
    const timer = window.setInterval(poll, 5000);
    document.addEventListener('visibilitychange', poll);
    onCleanup(() => {
      window.clearInterval(timer);
      document.removeEventListener('visibilitychange', poll);
    });
  });

  onCleanup(() => {
    clearRestartIntent();
    clearRestartFlow();
    window.removeEventListener('hashchange', onHashChange);
  });

  createEffect(() => {
    const tab = currentTab();
    if (tab === 'start') return;
    try {
      localStorage.setItem(ROUTE_STORAGE_KEY, tab);
    } catch {
      /* ignore */
    }
  });

  createEffect(on([configGeneration, statusReady, authAuthenticated], () => {
    if (authAuthenticated() && statusReady()) void bootstrap();
  }));

  const bootstrap = async () => {
    const tasks: Array<[string, () => Promise<unknown>]> = [
      ['capabilities', () => reloadCapabilities()],
      ['luaModules', () => reloadLuaModules()],
    ];
    for (const [label, task] of tasks) {
      try {
        await task();
      } catch (err) {
        const message = (err as Error).message || 'Failed to initialise: ' + label;
        pushToast(message, 'error', 4500);
      }
    }
  };

  const runRestartPoll = async (deadlineAt: number, controller: AbortController) => {
    const previousBootId = restartPreviousBootId;
    if (!previousBootId) return;
    const outcome: RestartPollOutcome = await pollRestartLifetime({
      previousBootId,
      deadlineAt,
      signal: controller.signal,
      fetchStatus,
    });
    if (controller.signal.aborted || !restartActive || restartController !== controller) return;

    switch (outcome.kind) {
      case 'confirmed': {
        if (restartReloadOnSuccess) {
          window.location.reload();
          return;
        }
        // The verified snapshot is the same payload the shared status cache
        // would fetch; applying it avoids a second request that could race a
        // session expiry and hide a confirmed restart.
        const target = restartTarget;
        applyStatusSnapshot(outcome.status);
        closeRestartOverlay();
        if (target) {
          void handleSelectTab(target);
        }
        return;
      }
      case 'auth-required':
        stopForExpiredSession({
          previousBootId,
          deadlineAt,
          targetTab: restartTarget,
        });
        return;
      case 'timeout':
        restartActive = false;
        setRestartOverlay({
          open: true,
          phase: 'error',
          error: restartTimeoutError(outcome.lastFailure),
          deadlineAt,
        });
        return;
      case 'unverifiable-previous':
        restartActive = false;
        setRestartOverlay({
          open: true,
          phase: 'error',
          error: t('restartOverlayBootUnknown') as string,
          deadlineAt,
        });
        return;
      case 'cancelled':
        return;
    }
  };

  /**
   * Continue a restart verification that was paused by an expired session.
   * The intent is consumed exactly once, so repeated login/visibility triggers
   * cannot loop; the poll keeps the original deadline and only reads status.
   */
  const resumeRestartAfterLogin = async () => {
    if (!authAuthenticated() || restartResumeActive) return;
    const pending = restartIntentState();
    if (pending.status !== 'live') return;

    restartResumeActive = true;
    const controller = new AbortController();
    restartResumeController = controller;
    const intent = pending.intent;
    setRestartOverlay({
      open: true,
      phase: 'polling',
      error: null,
      deadlineAt: intent.deadlineAt,
    });

    try {
      const outcome = await resumePendingRestart({
        signal: controller.signal,
        fetchStatus,
      });
      if (controller.signal.aborted || restartResumeController !== controller) return;

      switch (outcome.kind) {
        case 'confirmed': {
          // Same effect as the normal confirmation: the verified snapshot
          // emits the existing device-restarted toast and invalidates
          // boot-initialized configuration exactly when the boot changed.
          const previousStatus = appStatus();
          applyStatusSnapshot(outcome.status);
          if (!previousStatus) {
            // Sign-in's status refresh may have failed, leaving no cached
            // lifetime to compare. The resumed poll is still proof, so refresh
            // configuration and surface the success exactly once.
            invalidateConfig();
            pushToast(t('deviceRestarted'), 'info', 8000);
          }
          closeRestartOverlay();
          if (outcome.targetTab && LEAF_IDS.includes(outcome.targetTab)) {
            void handleSelectTab(outcome.targetTab);
          }
          return;
        }
        case 'auth-required':
          // The new session expired too; re-arm the same bounded deadline and
          // wait for another sign-in instead of retrying in a loop.
          stopForExpiredSession(intent);
          return;
        case 'timeout':
          setRestartOverlay({
            open: true,
            phase: 'error',
            error: restartTimeoutError(outcome.lastFailure),
            deadlineAt: intent.deadlineAt,
          });
          return;
        case 'unverifiable-previous':
          setRestartOverlay({
            open: true,
            phase: 'error',
            error: t('restartOverlayBootUnknown') as string,
            deadlineAt: intent.deadlineAt,
          });
          return;
        case 'stale':
        case 'none':
          // The deadline expired between sign-in and the first probe. The
          // intent is already gone; close quietly instead of claiming success.
          setRestartOverlay({ open: false, phase: 'requesting', error: null });
          return;
        case 'cancelled':
          return;
      }
    } finally {
      if (restartResumeController === controller) restartResumeController = null;
      restartResumeActive = false;
    }
  };

  const handleRestartRequest = async (options?: RestartRequestOptions) => {
    // A new request supersedes any verification left pending by an earlier one.
    clearRestartIntent();
    // A restart cannot be verified without a prior lifetime marker. Refusing
    // here is safer than accepting the first 200 from an old server.
    const previousBootId = appStatus()?.boot_id;
    if (typeof previousBootId !== 'string' || previousBootId.trim() === '') {
      clearRestartFlow();
      setRestartOverlay({
        open: true,
        phase: 'error',
        error: t('restartOverlayBootUnknown') as string,
        deadlineAt: Date.now() + RESTART_DEADLINE_MS,
      });
      return;
    }
    if (!(await confirmDiscardDrafts())) return;
    clearRestartFlow();
    restartActive = true;
    restartTarget = options?.targetTab ?? null;
    restartReloadOnSuccess = options?.reloadOnSuccess ?? false;
    restartPreviousBootId = previousBootId.trim();
    restartStartedAt = Date.now();
    const deadlineAt = restartStartedAt + RESTART_DEADLINE_MS;
    const controller = new AbortController();
    restartController = controller;
    setRestartOverlay({
      open: true,
      phase: 'requesting',
      error: null,
      deadlineAt,
    });

    try {
      await restartDevice();
      if (controller.signal.aborted || restartController !== controller) return;
      setRestartOverlay({
        open: true,
        phase: 'cooldown',
        error: null,
        deadlineAt,
      });
      restartTimer = setTimeout(() => {
        restartTimer = null;
        if (!restartActive || restartController !== controller) return;
        setRestartOverlay({
          open: true,
          phase: 'polling',
          error: null,
          deadlineAt,
        });
        void runRestartPoll(deadlineAt, controller);
      }, RESTART_COOLDOWN_MS);
    } catch (err) {
      if (controller.signal.aborted || restartController !== controller) return;
      if (err instanceof HttpError && err.status === 401) {
        stopForExpiredSession();
        return;
      }
      restartActive = false;
      setRestartOverlay({
        open: true,
        phase: 'error',
        error: (err as Error).message,
        deadlineAt,
      });
    }
  };

  const restartAfterSave = () => void handleRestartRequest({ reloadOnSuccess: true });

  return (
    <>
      <Show
        when={authReady() && authAuthenticated()}
        fallback={
          <AuthPage
            ready={authReady()}
            configured={authConfigured()}
            error={authError()}
            busy={authBusy()}
            onSubmit={handleAuthSubmit}
            onRetry={() => void refreshAuthStatus()}
          />
        }
      >
        <Show when={deviceConnected() && configSyncError()}>
          <Banner kind="error" class="m-4">
            {t('configSyncFailed')}
            <Button
              class="ml-3"
              onClick={() => void retryConfigSync().catch(() => undefined)}
            >
              {t('configReload')}
            </Button>
          </Banner>
        </Show>
        <Show when={appStatus()}>
          <Show when={configGeneration() + 1} keyed>
            {(_generation) => (
              <fieldset
                class="min-w-0 border-0 m-0 p-0"
                disabled={!deviceConnected() || configSyncError()}
              >
                <Show
                  when={currentTab() === 'start'}
                  fallback={
                    <Layout
                      currentTab={currentTab() as TabId}
                      onSelectTab={handleSelectTab}
                      onLogout={() => void handleLogout()}
                      restarting={restartOverlay().open}
                    >
                      <Suspense fallback={<div class="p-6 text-[var(--color-text-muted)]">{t('statusLoading')}</div>}>
                        <Show when={currentTab() === 'status'}>
                          <StatusPage onRestartRequest={() => void handleRestartRequest()} />
                        </Show>
                        <DraftPage tab="basic" active={currentTab() === 'basic'}>
                          <BasicPage onRestartRequest={restartAfterSave} />
                        </DraftPage>
                        <DraftPage tab="system" active={currentTab() === 'system'}>
                          <SystemPage onRestartRequest={restartAfterSave} />
                        </DraftPage>
                        <DraftPage tab="llm" active={currentTab() === 'llm'}>
                          <LlmPage />
                        </DraftPage>
                        <DraftPage tab="im" active={currentTab() === 'im'}>
                          <ImPage onRestartRequest={restartAfterSave} />
                        </DraftPage>
                        <DraftPage tab="webreq" active={currentTab() === 'webreq'}>
                          <WebReqPage onRestartRequest={restartAfterSave} />
                        </DraftPage>
                        <DraftPage tab="memory" active={currentTab() === 'memory'}>
                          <MemoryPage />
                        </DraftPage>
                        <DraftPage tab="webim" active={currentTab() === 'webim'}>
                          <WebImPage />
                        </DraftPage>
                        <DraftPage tab="capabilities" active={currentTab() === 'capabilities'}>
                          <DeveloperSection current="capabilities" onSelect={handleSelectTab}>
                            <CapabilitiesPage onRestartRequest={restartAfterSave} />
                          </DeveloperSection>
                        </DraftPage>
                        <DraftPage tab="skills" active={currentTab() === 'skills'}>
                          <DeveloperSection current="skills" onSelect={handleSelectTab}>
                            <SkillsPage onRestartRequest={restartAfterSave} />
                          </DeveloperSection>
                        </DraftPage>
                        <Show when={currentTab() === 'skillcatalog'}>
                          <SkillsCatalogPage />
                        </Show>
                        <DraftPage tab="files" active={currentTab() === 'files'}>
                          <FilesPage active={currentTab() === 'files'} />
                        </DraftPage>
                        <DraftPage tab="automations" active={currentTab() === 'automations'}>
                          <AutomationsPage active={currentTab() === 'automations'} />
                        </DraftPage>
                      </Suspense>
                    </Layout>
                  }
                >
                  <Suspense
                    fallback={
                      <div class="p-6 text-[var(--color-text-muted)]">{t('statusLoading')}</div>
                    }
                  >
                    <SetupWizardPage
                      onRestartRequest={(targetTab) => void handleRestartRequest({ targetTab })}
                    />
                  </Suspense>
                </Show>
              </fieldset>
            )}
          </Show>
        </Show>
        <Show when={!deviceConnected() && !restartOverlay().open}>
          <ConnectionOverlay />
        </Show>
        <RestartOverlay state={restartOverlay()} onClose={closeRestartOverlay} />
      </Show>
      <ConfirmDialogHost />
      <ToastViewport />
    </>
  );
};

export default App;
