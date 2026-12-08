import { Show, createEffect, createSignal, onCleanup, type Component, type JSX } from 'solid-js';
import { Sidebar } from './Sidebar';
import { StatusBar } from './StatusBar';
import { t } from '../../i18n';
import { confirmTabSwitch, type TabId } from '../../state/dirty';

type LayoutProps = {
  currentTab: TabId;
  onSelectTab: (id: TabId) => void;
  onLogout: () => void;
  restarting?: boolean;
  children: JSX.Element;
};

/** Page-specific measure. Chat uses the full workspace, tables get more room,
 *  settings stay in a readable column. */
const PAGE_WIDTHS: Record<TabId, string> = {
  status: 'max-w-[1440px]',
  automations: 'max-w-[1440px]',
  files: 'max-w-[1600px]',
  memory: 'max-w-[1280px]',
  capabilities: 'max-w-[1280px]',
  skills: 'max-w-[1100px]',
  skillcatalog: 'max-w-[1280px]',
  basic: 'max-w-[1080px]',
  llm: 'max-w-[1080px]',
  im: 'max-w-[1080px]',
  webreq: 'max-w-[1080px]',
  webim: 'max-w-none',
};

const SIDEBAR_STORAGE_KEY = 'esp-claw-sidebar-collapsed';

export const Layout: Component<LayoutProps> = (props) => {
  const [collapsed, setCollapsed] = createSignal(
    (() => {
      try {
        return localStorage.getItem(SIDEBAR_STORAGE_KEY) === '1';
      } catch {
        return false;
      }
    })(),
  );
  const [mobileOpen, setMobileOpen] = createSignal(false);

  createEffect(() => {
    try {
      localStorage.setItem(SIDEBAR_STORAGE_KEY, collapsed() ? '1' : '0');
    } catch {
      /* ignore */
    }
  });

  createEffect(() => {
    if (!mobileOpen()) return;
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setMobileOpen(false);
    };
    document.addEventListener('keydown', onKeyDown);
    onCleanup(() => document.removeEventListener('keydown', onKeyDown));
  });

  const handleSelect = async (next: TabId) => {
    if (next === props.currentTab) {
      setMobileOpen(false);
      return;
    }
    if (!(await confirmTabSwitch())) return;
    props.onSelectTab(next);
    setMobileOpen(false);
  };

  const isChat = () => props.currentTab === 'webim';

  return (
    <div class="flex h-dvh min-h-screen overflow-hidden">
      <Show when={mobileOpen()}>
        <button
          type="button"
          class="fixed inset-0 z-40 bg-black/55 lg:hidden"
          aria-label={t('closeMenu') as string}
          onClick={() => setMobileOpen(false)}
        />
      </Show>
      <Sidebar
        current={props.currentTab}
        onSelect={handleSelect}
        collapsed={collapsed()}
        onToggleCollapsed={() => setCollapsed(!collapsed())}
        mobileOpen={mobileOpen()}
        onCloseMobile={() => setMobileOpen(false)}
      />
      <div class="flex min-w-0 flex-1 flex-col">
        <StatusBar
          restarting={props.restarting}
          hideModel={props.currentTab === 'webim'}
          onLogout={props.onLogout}
          leadingSlot={
            <button
              type="button"
              class="inline-flex h-9 w-9 shrink-0 items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-text-muted)] transition hover:bg-white/[0.05] hover:text-[var(--color-text-primary)] lg:hidden"
              aria-label={t('openMenu') as string}
              aria-expanded={mobileOpen()}
              onClick={() => setMobileOpen(true)}
            >
              <svg
                class="h-5 w-5"
                viewBox="0 0 24 24"
                fill="none"
                stroke="currentColor"
                stroke-width="2"
                stroke-linecap="round"
                stroke-linejoin="round"
              >
                <path d="M3 6h18" />
                <path d="M3 12h18" />
                <path d="M3 18h18" />
              </svg>
            </button>
          }
        />
        <main class={isChat() ? 'min-h-0 flex-1 overflow-hidden' : 'min-h-0 flex-1 overflow-y-auto'}>
          <div
            class={[
              'mx-auto w-full',
              isChat() ? 'h-full' : ['px-3 py-3 sm:px-5 sm:py-5', PAGE_WIDTHS[props.currentTab]].join(' '),
            ].join(' ')}
          >
            {props.children}
          </div>
        </main>
      </div>
    </div>
  );
};
