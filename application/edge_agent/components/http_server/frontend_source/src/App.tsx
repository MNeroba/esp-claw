import { createEffect, createMemo, createSignal, lazy, on, onCleanup, onMount, Show, Suspense } from 'solid-js';
import type { Component } from 'solid-js';

import {
  createAdminPassword,
  fetchAuthStatus,
  fetchStatus,
  loginAdmin,
  logoutAdmin,
  restartDevice,
} from './api/client';
import { Layout } from './components/layout/Layout';
import { AuthPage } from './pages/AuthPage';
import { LEAF_IDS } from './components/layout/Sidebar';
import { RestartOverlay, type RestartOverlayState } from './components/system/RestartOverlay';
import { ConnectionOverlay } from './components/system/ConnectionOverlay';
import { Button } from './components/ui/Button';
import { Banner } from './components/ui/Banner';
import { ToastViewport } from './components/ui/ToastViewport';
import { ConfirmDialogHost } from './components/ui/ConfirmDialog';
import { t } from './i18n';
import { anyDirty, confirmTabSwitch, type TabId } from './state/dirty';
import {
  appStatus,
  configGeneration,
  configSyncError,
  deviceConnected,
  invalidateConfig,
  reloadCapabilities,
  reloadLuaModules,
  reloadStatus,
} from './state/config';
import { pushToast } from './state/toast';

const StatusPage = lazy(() =>
  import('./pages/StatusPage').then((mod) => ({ default: mod.StatusPage })),
);
const BasicPage = lazy(() =>
  import('./pages/BasicPage').then((mod) => ({ default: mod.BasicPage })),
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
  if (hash && ROUTE_ALIASES[hash]) return ROUTE_ALIASES[hash];
  if (LEAF_IDS.includes(hash as TabId)) return hash as TabId;
  // No explicit route: reopen the last page, otherwise start in Chat for a
  // configured device. The Setup Wizard keeps `#start` as an explicit route.
  return readStoredTab() ?? 'webim';
}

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
  let pollController: AbortController | null = null;
  let restartStartedAt = 0;
  let restartTarget: TabId | null = null;
  let restartReloadOnSuccess = false;
  let restartActive = false;

  const refreshAuthStatus = async () => {
    try {
      const state = await fetchAuthStatus();
      setAuthConfigured(state.configured);
      setAuthAuthenticated(state.authenticated);
      setAuthReady(true);
      setAuthError('');
      return state;
    } catch (error) {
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
    }
  };

  const handleLogout = async () => {
    try {
      await logoutAdmin();
    } finally {
      setAuthAuthenticated(false);
      setAuthError('');
    }
  };

  const clearRestartFlow = () => {
    restartActive = false;
    if (restartTimer) {
      clearTimeout(restartTimer);
      restartTimer = null;
    }
    pollController?.abort();
    pollController = null;
    restartReloadOnSuccess = false;
  };

  const closeRestartOverlay = () => {
    clearRestartFlow();
    setRestartOverlay({ open: false, phase: 'requesting', error: null });
  };

  const onHashChange = async () => {
    const next = readTabFromHash();
    if (next === currentTab()) return;
    if (anyDirty()) {
      // Restore the old hash immediately so a cancelled navigation never
      // leaves the address bar and the rendered page out of sync.
      window.location.hash = '#' + currentTab();
      if (!(await confirmTabSwitch())) return;
    }
    setCurrentTab(next);
  };

  onMount(() => {
    window.addEventListener('hashchange', onHashChange);
    const poll = async () => {
      if (document.hidden) return;
      const auth = await refreshAuthStatus();
      if (auth?.authenticated) void reloadStatus().catch(() => undefined);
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
    clearRestartFlow();
    window.removeEventListener('hashchange', onHashChange);
  });

  createEffect(() => {
    const tab = currentTab();
    window.location.hash = '#' + tab;
    if (tab === 'start') return;
    try {
      localStorage.setItem(ROUTE_STORAGE_KEY, tab);
    } catch {
      /* ignore */
    }
  });

  const handleSelectTab = (next: TabId) => {
    setCurrentTab(next);
  };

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

  const scheduleNextPoll = () => {
    if (!restartActive) return;
    const deadlineAt = restartStartedAt + 30000;
    if (Date.now() >= deadlineAt) {
      setRestartOverlay({
        open: true,
        phase: 'error',
        error: t('restartOverlayTimeout') as string,
        deadlineAt,
      });
      return;
    }

    restartTimer = setTimeout(async () => {
      if (!restartActive) return;
      pollController?.abort();
      pollController = new AbortController();
      try {
        await fetchStatus(pollController.signal);
        if (restartReloadOnSuccess) {
          window.location.reload();
          return;
        }
        await reloadStatus();
        closeRestartOverlay();
        if (restartTarget) {
          setCurrentTab(restartTarget);
        }
      } catch (err) {
        if (!restartActive) return;
        if ((err as Error).name !== 'AbortError') {
          setRestartOverlay({
            open: true,
            phase: 'polling',
            error: null,
            deadlineAt,
          });
        }
        scheduleNextPoll();
      }
    }, 2000);
  };

  const handleRestartRequest = async (options?: RestartRequestOptions) => {
    clearRestartFlow();
    restartActive = true;
    restartTarget = options?.targetTab ?? null;
    restartReloadOnSuccess = options?.reloadOnSuccess ?? false;
    restartStartedAt = Date.now();
    const deadlineAt = restartStartedAt + 30000;
    setRestartOverlay({
      open: true,
      phase: 'requesting',
      error: null,
      deadlineAt,
    });

    try {
      await restartDevice();
      setRestartOverlay({
        open: true,
        phase: 'cooldown',
        error: null,
        deadlineAt,
      });
      restartTimer = setTimeout(() => {
        setRestartOverlay({
          open: true,
          phase: 'polling',
          error: null,
          deadlineAt,
        });
        scheduleNextPoll();
      }, 5000);
    } catch (err) {
      setRestartOverlay({
        open: true,
        phase: 'error',
        error: (err as Error).message,
        deadlineAt,
      });
    }
  };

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
              onClick={() =>
                void reloadStatus()
                  .then(() => invalidateConfig())
                  .catch(() => undefined)
              }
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
                    <Suspense
                      fallback={
                        <div class="p-6 text-[var(--color-text-muted)]">{t('statusLoading')}</div>
                      }
                    >
                      <Show when={currentTab() === 'status'}>
                        <StatusPage onRestartRequest={() => void handleRestartRequest()} />
                      </Show>
                      <Show when={currentTab() === 'basic'}>
                        <BasicPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'llm'}>
                        <LlmPage />
                      </Show>
                      <Show when={currentTab() === 'im'}>
                        <ImPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'webreq'}>
                        <WebReqPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'memory'}>
                        <MemoryPage />
                      </Show>
                      <Show when={currentTab() === 'webim'}>
                        <WebImPage />
                      </Show>
                      <Show when={currentTab() === 'capabilities'}>
                        <CapabilitiesPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'skills'}>
                        <SkillsPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'skillcatalog'}>
                        <SkillsCatalogPage />
                      </Show>
                      <Show when={currentTab() === 'files'}>
                        <FilesPage />
                      </Show>
                      <Show when={currentTab() === 'automations'}>
                        <AutomationsPage />
                      </Show>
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
