import {
  Activity,
  Blocks,
  CalendarClock,
  ChevronLeft,
  DatabaseZap,
  Folder,
  MessageSquareCode,
  MessagesSquare,
  Search,
  Settings,
  Sparkles,
  SquareFunction,
  WifiPen,
  X,
} from 'lucide-solid';
import { createEffect, createSignal, For, onCleanup, Show, type Component } from 'solid-js';
import { t } from '../../i18n';
import { isDirty, type TabId } from '../../state/dirty';

const iconClass = 'h-[1.05rem] w-[1.05rem] shrink-0';

const IconStatus: Component = () => <Activity class={iconClass} />;
const IconWifi: Component = () => <WifiPen class={iconClass} />;
const IconLlm: Component = () => <MessageSquareCode class={iconClass} />;
const IconSearch: Component = () => <Search class={iconClass} />;
const IconMemory: Component = () => <DatabaseZap class={iconClass} />;
const IconCaps: Component = () => <Blocks class={iconClass} />;
const IconSkills: Component = () => <SquareFunction class={iconClass} />;
const IconFiles: Component = () => <Folder class={iconClass} />;
const IconWebIm: Component = () => <MessagesSquare class={iconClass} />;
const IconAutomations: Component = () => <CalendarClock class={iconClass} />;
const IconSettings: Component = () => <Settings class={iconClass} />;
const IconSkillsCatalog: Component = () => <Sparkles class={iconClass} />;
/* Telegram uses the same message-square glyph as the chat section; use a
 * distinct small icon so the two entries are not confused. */
const IconMessage: Component = () => <MessageSquareCode class={iconClass} />;


export type LeafNode = {
  kind: 'leaf';
  id: TabId;
  labelKey:
    | 'navStatus'
    | 'navBasic'
    | 'navLlm'
    | 'navIm'
    | 'navWebReq'
    | 'navMemory'
    | 'navCapabilities'
    | 'navLuaModules'
    | 'navFiles'
    | 'navWebIm'
    | 'navAutomations'
    | 'navChat'
    | 'navTools'
    | 'navSkills';
  icon: Component;
};

export type GroupNode = {
  kind: 'group';
  id: string;
  labelKey: 'navSettings';
  icon: Component;
  children: LeafNode[];
};

export type SectionNode = {
  id: string;
  labelKey: 'navAgent' | 'navDevice';
  nodes: Array<LeafNode | GroupNode>;
};

export const NAV_TREE: SectionNode[] = [
  {
    id: 'agent',
    labelKey: 'navAgent',
    nodes: [
      { kind: 'leaf', id: 'webim', labelKey: 'navChat', icon: IconWebIm },
      { kind: 'leaf', id: 'automations', labelKey: 'navAutomations', icon: IconAutomations },
      { kind: 'leaf', id: 'memory', labelKey: 'navMemory', icon: IconMemory },
      { kind: 'leaf', id: 'skillcatalog', labelKey: 'navSkills', icon: IconSkillsCatalog },
    ],
  },
  {
    id: 'device',
    labelKey: 'navDevice',
    nodes: [
      { kind: 'leaf', id: 'status', labelKey: 'navStatus', icon: IconStatus },
      { kind: 'leaf', id: 'capabilities', labelKey: 'navTools', icon: IconCaps },
      { kind: 'leaf', id: 'files', labelKey: 'navFiles', icon: IconFiles },
      {
        kind: 'group',
        id: 'settings',
        labelKey: 'navSettings',
        icon: IconSettings,
        children: [
          { kind: 'leaf', id: 'basic', labelKey: 'navBasic', icon: IconWifi },
          { kind: 'leaf', id: 'llm', labelKey: 'navLlm', icon: IconLlm },
          { kind: 'leaf', id: 'im', labelKey: 'navIm', icon: IconMessage },
          { kind: 'leaf', id: 'webreq', labelKey: 'navWebReq', icon: IconSearch },
          { kind: 'leaf', id: 'skills', labelKey: 'navLuaModules', icon: IconSkills },
        ],
      },
    ],
  },
];

export const LEAF_IDS = collectLeafIds(NAV_TREE);

function collectLeafIds(nodes: SectionNode[]): TabId[] {
  const out: TabId[] = [];
  for (const section of nodes) {
    for (const node of section.nodes) {
      if (node.kind === 'leaf') out.push(node.id);
      else out.push(...node.children.map((child) => child.id));
    }
  }
  return out;
}

function groupContains(group: GroupNode, id: TabId): boolean {
  return group.children.some((child) => child.id === id);
}

function groupDirty(group: GroupNode): boolean {
  return group.children.some((child) => isDirty(child.id));
}


type SidebarProps = {
  current: TabId;
  onSelect: (id: TabId) => void;
  collapsed: boolean;
  onToggleCollapsed: () => void;
  mobileOpen: boolean;
  onCloseMobile: () => void;
};

const EXPANDED_STORAGE_KEY = 'esp-claw-sidebar-expanded';

function readExpanded(): Set<string> {
  try {
    const raw = localStorage.getItem(EXPANDED_STORAGE_KEY);
    if (raw) {
      const parsed = JSON.parse(raw);
      if (Array.isArray(parsed)) {
        return new Set(parsed.filter((v) => typeof v === 'string'));
      }
    }
  } catch {
    /* ignore */
  }
  return new Set(['settings']);
}

export const Sidebar: Component<SidebarProps> = (props) => {
  const [expanded, setExpanded] = createSignal<Set<string>>(readExpanded());
  const [flyout, setFlyout] = createSignal<string | null>(null);

  const isCollapsed = () => props.collapsed;
  const isMobile = () => props.mobileOpen;

  const persistExpanded = (next: Set<string>) => {
    setExpanded(next);
    try {
      localStorage.setItem(EXPANDED_STORAGE_KEY, JSON.stringify(Array.from(next)));
    } catch {
      /* ignore */
    }
  };

  const toggleGroup = (id: string) => {
    const next = new Set(expanded());
    if (next.has(id)) next.delete(id);
    else next.add(id);
    persistExpanded(next);
    setFlyout(null);
  };

  // Keep the active section visible without writing storage during a memos.
  createEffect(() => {
    const current = props.current;
    for (const section of NAV_TREE) {
      for (const node of section.nodes) {
        if (node.kind !== 'group' || !groupContains(node, current)) continue;
        if (!expanded().has(node.id)) {
          const next = new Set(expanded());
          next.add(node.id);
          persistExpanded(next);
        }
        return;
      }
    }
  });

  const closeFlyout = () => setFlyout(null);

  createEffect(() => {
    if (!flyout()) return;
    const onPointerDown = (event: PointerEvent) => {
      const target = event.target as HTMLElement | null;
      if (target?.closest('[data-nav-flyout], [data-nav-group]')) return;
      closeFlyout();
    };
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') closeFlyout();
    };
    document.addEventListener('pointerdown', onPointerDown);
    document.addEventListener('keydown', onKeyDown);
    onCleanup(() => {
      document.removeEventListener('pointerdown', onPointerDown);
      document.removeEventListener('keydown', onKeyDown);
    });
  });

  const handleSelect = (id: TabId) => {
    closeFlyout();
    props.onSelect(id);
    props.onCloseMobile();
  };

  const leafClass = (active: boolean, collapsed: boolean) =>
    [
      'group relative flex w-full items-center rounded-[var(--radius-sm)] text-left transition',
      collapsed ? 'justify-center px-0 py-2.5' : 'gap-2.5 px-2.5 py-[0.42rem]',
      active
        ? 'bg-white/[0.055] text-[var(--color-text-primary)]'
        : 'text-[var(--color-text-secondary)] hover:bg-white/[0.035] hover:text-[var(--color-text-primary)]',
    ].join(' ');

  const renderLeaf = (leaf: LeafNode, collapsed: boolean, indent = false) => (
    <button
      type="button"
      class={[
        leafClass(props.current === leaf.id, collapsed),
        collapsed ? '' : indent ? 'pl-8' : '',
      ].join(' ')}
      onClick={() => handleSelect(leaf.id)}
      title={collapsed ? (t(leaf.labelKey) as string) : undefined}
      aria-label={t(leaf.labelKey) as string}
      aria-current={props.current === leaf.id ? 'page' : undefined}
    >
      <Show when={props.current === leaf.id}>
        <span
          class="absolute left-0 top-1.5 bottom-1.5 w-[2px] rounded-full bg-[var(--color-accent)]"
          aria-hidden="true"
        />
      </Show>
      <span class="relative inline-flex">
        <leaf.icon />
        <Show when={collapsed && isDirty(leaf.id)}>
          <span class="absolute -right-1 -top-1 h-1.5 w-1.5 rounded-full bg-[var(--color-orange)]" />
        </Show>
      </span>
      <Show when={!collapsed}>
        <span class="min-w-0 flex-1 text-[0.85rem] leading-snug">{t(leaf.labelKey)}</span>
        <Show when={isDirty(leaf.id)}>
          <span
            class="h-1.5 w-1.5 shrink-0 rounded-full bg-[var(--color-orange)]"
            title={t('unsavedIndicator') as string}
          />
        </Show>
      </Show>
    </button>
  );

  const renderGroup = (group: GroupNode, collapsed: boolean) => {
    const activeChild = () => groupContains(group, props.current);
    const open = () => collapsed ? flyout() === group.id : expanded().has(group.id);

    return (
      <div class="relative" data-nav-group>
        <button
          type="button"
          class={[
            'group relative flex w-full items-center rounded-[var(--radius-sm)] text-left transition',
            collapsed ? 'justify-center px-0 py-2.5' : 'gap-2.5 px-2.5 py-[0.42rem]',
            activeChild()
              ? 'bg-white/[0.04] text-[var(--color-text-primary)]'
              : 'text-[var(--color-text-secondary)] hover:bg-white/[0.035] hover:text-[var(--color-text-primary)]',
          ].join(' ')}
          onClick={() => {
            if (collapsed) {
              setFlyout(flyout() === group.id ? null : group.id);
            } else {
              toggleGroup(group.id);
            }
          }}
          title={collapsed ? (t(group.labelKey) as string) : undefined}
          aria-label={t(group.labelKey) as string}
          aria-expanded={open()}
        >
          <Show when={collapsed && activeChild()}>
            <span
              class="absolute left-0 top-1.5 bottom-1.5 w-[2px] rounded-full bg-[var(--color-accent)]"
              aria-hidden="true"
            />
          </Show>
          <span class="relative inline-flex">
            <group.icon />
            <Show when={collapsed && groupDirty(group)}>
              <span class="absolute -right-1 -top-1 h-1.5 w-1.5 rounded-full bg-[var(--color-orange)]" />
            </Show>
          </span>
          <Show when={!collapsed}>
            <span class="min-w-0 flex-1 text-[0.85rem] leading-snug">{t(group.labelKey)}</span>
            <Show when={groupDirty(group)}>
              <span class="h-1.5 w-1.5 shrink-0 rounded-full bg-[var(--color-orange)]" />
            </Show>
            <svg
              class={[
                'h-3.5 w-3.5 shrink-0 text-[var(--color-text-muted)] transition-transform',
                open() ? 'rotate-90' : '',
              ].join(' ')}
              viewBox="0 0 24 24"
              fill="none"
              stroke="currentColor"
              stroke-width="2"
              stroke-linecap="round"
              stroke-linejoin="round"
            >
              <path d="M9 6l6 6-6 6" />
            </svg>
          </Show>
        </button>

        <Show when={collapsed && flyout() === group.id}>
          <div
            class="absolute left-full top-0 z-[70] ml-2 w-56 rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] p-1.5 shadow-[0_18px_48px_rgba(0,0,0,0.45)]"
            data-nav-flyout
          >
            <div class="px-2 pb-1.5 pt-1 text-[0.64rem] font-semibold uppercase tracking-[0.12em] text-[var(--color-text-muted)]">
              {t(group.labelKey)}
            </div>
            <div class="flex flex-col gap-0.5">
              <For each={group.children}>
                {(leaf) => renderLeaf(leaf, false)}
              </For>
            </div>
          </div>
        </Show>

        <Show when={!collapsed && open()}>
          <ul class="mt-0.5 flex list-none flex-col gap-0.5 p-0">
            <For each={group.children}>
              {(leaf) => <li>{renderLeaf(leaf, false, true)}</li>}
            </For>
          </ul>
        </Show>
      </div>
    );
  };

  return (
    <aside
      class={[
        'fixed inset-y-0 left-0 z-50 flex w-72 max-w-[88vw] flex-col border-r border-[var(--color-border-subtle)] bg-[var(--color-bg-surface)] transition-transform duration-200',
        'lg:static lg:z-auto lg:max-w-none lg:translate-x-0',
        props.mobileOpen ? 'translate-x-0' : '-translate-x-full',
        props.collapsed ? 'lg:w-16' : 'lg:w-64',
      ].join(' ')}
      aria-label={t('navMenu') as string}
    >
      <div class="flex h-14 shrink-0 items-center justify-between border-b border-[var(--color-border-subtle)] px-3">
        <Show when={isMobile()}>
          <span class="ml-1 text-[0.78rem] font-semibold tracking-wide text-[var(--color-text-secondary)]">
            ESP-Claw
          </span>
        </Show>
        <button
          type="button"
          onClick={isMobile() ? props.onCloseMobile : props.onToggleCollapsed}
          class={[
            'inline-flex h-8 w-8 shrink-0 items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-text-muted)] transition hover:bg-white/[0.05] hover:text-[var(--color-text-primary)]',
            !isMobile() && !props.collapsed ? 'ml-auto' : '',
          ].join(' ')}
          aria-label={isMobile() ? (t('closeMenu') as string) : (t('toggleSidebar') as string)}
        >
          <Show when={isMobile()} fallback={<ChevronLeft class={['h-4 w-4 transition-transform', props.collapsed ? 'rotate-180' : ''].join(' ')} />}>
            <X class="h-4 w-4" />
          </Show>
        </button>
      </div>

      <nav
        class={[
          'flex-1 px-2 py-2',
          props.collapsed ? 'overflow-visible' : 'overflow-y-auto',
        ].join(' ')}
      >
        <For each={NAV_TREE}>
          {(section, sectionIndex) => (
            <div class={sectionIndex() > 0 ? 'mt-2' : ''}>
              <Show
                when={!isCollapsed()}
                fallback={
                  <Show when={sectionIndex() > 0}>
                    <div class="mx-2 my-2 border-t border-[var(--color-border-subtle)]" />
                  </Show>
                }
              >
                <div class="px-2.5 pb-1 pt-1 text-[0.62rem] font-semibold uppercase tracking-[0.14em] text-[var(--color-text-muted)]">
                  {t(section.labelKey)}
                </div>
              </Show>
              <ul class="flex list-none flex-col gap-0.5 p-0">
                <For each={section.nodes}>
                  {(node) => (
                    <li>
                      {node.kind === 'leaf'
                        ? renderLeaf(node, isCollapsed())
                        : renderGroup(node, isCollapsed())}
                    </li>
                  )}
                </For>
              </ul>
            </div>
          )}
        </For>
      </nav>
    </aside>
  );
};
