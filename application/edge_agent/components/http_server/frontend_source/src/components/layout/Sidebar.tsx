import {
  Activity, Blocks, CalendarClock, ChevronLeft, Cpu, DatabaseZap, Folder,
  MessageSquareCode, MessagesSquare, Search, Send, Sparkles, WifiPen, X,
} from 'lucide-solid';
import { createEffect, createSignal, For, on, Show, type Component } from 'solid-js';
import { t, type TKey } from '../../i18n';
import { isDirty, type TabId } from '../../state/dirty';
import { ChevronIcon } from '../ui/ConfigBlocks';

type NavItem = { id: TabId; label: TKey; icon: typeof Activity };
type NavSection = { label: 'navAgent' | 'navDevice' | 'navSettings'; items: NavItem[] };

const NAV_SECTIONS: NavSection[] = [
  {
    label: 'navAgent',
    items: [
      { id: 'webim', label: 'navChat', icon: MessagesSquare },
      { id: 'automations', label: 'navAutomations', icon: CalendarClock },
      { id: 'memory', label: 'navMemory', icon: DatabaseZap },
      { id: 'skillcatalog', label: 'navSkills', icon: Sparkles },
    ],
  },
  {
    label: 'navDevice',
    items: [
      { id: 'status', label: 'navStatus', icon: Activity },
      { id: 'files', label: 'navFiles', icon: Folder },
    ],
  },
  {
    label: 'navSettings',
    items: [
      { id: 'basic', label: 'navBasic', icon: WifiPen },
      { id: 'llm', label: 'navLlm', icon: MessageSquareCode },
      { id: 'im', label: 'navIm', icon: Send },
      { id: 'webreq', label: 'navWebReq', icon: Search },
      { id: 'system', label: 'navSystem', icon: Cpu },
      { id: 'capabilities', label: 'navDeveloper', icon: Blocks },
    ],
  },
];

// Both Developer subsections retain their original routes and independent drafts.
export const LEAF_IDS: TabId[] = [...NAV_SECTIONS.flatMap(section => section.items.map(item => item.id)), 'skills'];
const sidebarId = (id: TabId) => id === 'skills' ? 'capabilities' : id;
const hasDraft = (id: TabId) => isDirty(id) || (id === 'capabilities' && isDirty('skills'));

type SidebarProps = {
  current: TabId;
  onSelect: (id: TabId) => void;
  collapsed: boolean;
  onToggleCollapsed: () => void;
  mobileOpen: boolean;
  onCloseMobile: () => void;
};

const EXPANDED_STORAGE_KEY = 'esp-claw-sidebar-expanded';

function readExpansion(): string[] {
  try {
    const raw = JSON.parse(localStorage.getItem(EXPANDED_STORAGE_KEY) ?? 'null');
    if (Array.isArray(raw)) return raw.filter(id => typeof id === 'string');
  } catch { /* Storage is optional. */ }
  return ['settings'];
}

export const Sidebar: Component<SidebarProps> = (props) => {
  const [expansion, setExpansion] = createSignal(readExpansion());
  const compact = () => props.collapsed && !props.mobileOpen;
  const settingsOpen = () => expansion().includes('settings');
  const setSettingsOpen = (open: boolean) => {
    if (open === settingsOpen()) return;
    const next = open ? [...expansion(), 'settings'] : expansion().filter(id => id !== 'settings');
    setExpansion(next);
    try {
      localStorage.setItem(EXPANDED_STORAGE_KEY, JSON.stringify(next));
    } catch { /* Storage is optional. */ }
  };

  createEffect(on(() => props.current, id => {
    const settings = NAV_SECTIONS.find(section => section.label === 'navSettings');
    if (settings?.items.some(item => item.id === sidebarId(id))) setSettingsOpen(true);
  }));

  const headingClass = 'flex w-full items-center justify-between px-2.5 pb-1 pt-1 text-[0.62rem] font-semibold uppercase tracking-[0.14em] text-[var(--color-text-secondary)]';
  return (
    <aside
      class={[
        'fixed inset-y-0 left-0 z-50 flex w-72 max-w-[88vw] flex-col border-r border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] transition-transform duration-200',
        'lg:visible lg:static lg:z-auto lg:max-w-none lg:translate-x-0',
        props.mobileOpen ? 'visible translate-x-0' : 'invisible -translate-x-full',
        props.collapsed ? 'lg:w-16' : 'lg:w-64',
      ].join(' ')}
      aria-label={t('navMenu')}
    >
      <div class="flex h-14 shrink-0 items-center justify-between border-b border-[var(--color-border-subtle)] px-3">
        <Show when={props.mobileOpen}>
          <span class="ml-1 text-[0.78rem] font-semibold tracking-wide text-[var(--color-text-secondary)]">ESP-Claw</span>
        </Show>
        <button
          type="button"
          onClick={() => props.mobileOpen ? props.onCloseMobile() : props.onToggleCollapsed()}
          class="ml-auto inline-flex h-8 w-8 shrink-0 items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-text-muted)] hover:bg-white/[0.05] hover:text-[var(--color-text-primary)]"
          aria-label={t(props.mobileOpen ? 'closeMenu' : 'toggleSidebar')}
        >
          <Show when={props.mobileOpen} fallback={<ChevronLeft class={compact() ? 'h-4 w-4 rotate-180' : 'h-4 w-4'} />}>
            <X class="h-4 w-4" />
          </Show>
        </button>
      </div>

      <nav class="min-h-0 flex-1 overflow-y-auto px-2 py-2">
        <For each={NAV_SECTIONS}>
          {(section, index) => {
            const settings = section.label === 'navSettings';
            return (
              <section aria-label={t(section.label)} class={index() > 0 ? 'mt-2' : ''}>
                <Show when={!compact()} fallback={<Show when={index() > 0}><hr class="mx-2 my-2 border-[var(--color-border-subtle)]" /></Show>}>
                  <Show when={settings} fallback={<div class={headingClass}>{t(section.label)}</div>}>
                    <button
                      type="button" class={headingClass}
                      aria-expanded={settingsOpen()} aria-controls="sidebar-settings"
                      onClick={() => setSettingsOpen(!settingsOpen())}
                    >
                      {t(section.label)}
                      <ChevronIcon open={settingsOpen()} />
                    </button>
                  </Show>
                </Show>
                <Show when={!settings || settingsOpen() || compact()}>
                  <ul id={settings ? 'sidebar-settings' : undefined} class="flex list-none flex-col gap-0.5 p-0">
                    <For each={section.items}>
                      {item => {
                        const active = () => sidebarId(props.current) === item.id;
                        return (
                          <li>
                            <button
                              type="button"
                              class={[
                                'relative flex w-full items-center rounded-[var(--radius-sm)] text-left transition',
                                compact() ? 'justify-center px-0 py-2.5' : 'gap-2.5 px-2.5 py-[0.42rem]',
                                active() ? 'bg-white/[0.055] text-[var(--color-text-primary)]' : 'text-[var(--color-text-secondary)] hover:bg-white/[0.035] hover:text-[var(--color-text-primary)]',
                              ].join(' ')}
                              onClick={() => props.onSelect(active() ? props.current : item.id)}
                              title={compact() ? t(item.label) : undefined}
                              aria-label={t(item.label)} aria-current={active() ? 'page' : undefined}
                            >
                              <Show when={active()}>
                                <span class="absolute bottom-1.5 left-0 top-1.5 w-[2px] rounded-full bg-[var(--color-accent)]" aria-hidden="true" />
                              </Show>
                              <item.icon class="h-[1.05rem] w-[1.05rem] shrink-0" />
                              <Show when={!compact()}>
                                <span class="min-w-0 flex-1 text-[0.85rem] leading-snug">{t(item.label)}</span>
                              </Show>
                              <Show when={hasDraft(item.id)}>
                                <span
                                  class={'h-1.5 w-1.5 shrink-0 rounded-full bg-[var(--color-orange)] ' + (compact() ? 'absolute right-2 top-1' : '')}
                                  title={t('unsavedIndicator')}
                                />
                              </Show>
                            </button>
                          </li>
                        );
                      }}
                    </For>
                  </ul>
                </Show>
              </section>
            );
          }}
        </For>
      </nav>
    </aside>
  );
};
