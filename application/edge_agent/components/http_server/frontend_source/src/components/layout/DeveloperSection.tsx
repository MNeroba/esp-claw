import { For, Show, type ParentComponent } from 'solid-js';
import { t } from '../../i18n';
import { isDirty } from '../../state/dirty';
import { PageHeader } from '../ui/PageHeader';
import { TabShell } from './TabShell';

const sections = [
  { id: 'capabilities', title: 'sectionCapabilities' },
  { id: 'skills', title: 'sectionLuaModules' },
] as const;
type DeveloperRoute = typeof sections[number]['id'];

export const DeveloperSection: ParentComponent<{
  current: DeveloperRoute;
  onSelect: (id: DeveloperRoute) => void;
}> = props => (
  <TabShell>
    <PageHeader title={t('navDeveloper')} />
    <nav aria-label={t('navDeveloper')} class="flex flex-wrap gap-1 border-b border-[var(--color-border-subtle)] px-4 py-2">
      <For each={sections}>
        {section => (
          <button type="button" onClick={() => props.onSelect(section.id)}
            aria-label={t(section.title)} aria-current={props.current === section.id ? 'page' : undefined}
            class={'inline-flex items-center gap-2 rounded-[var(--radius-sm)] px-3 py-1.5 text-[0.85rem] ' +
              (props.current === section.id ? 'bg-white/[0.065] text-[var(--color-text-primary)]' : 'text-[var(--color-text-secondary)] hover:bg-white/[0.035]')}>
            {t(section.title)}
            <Show when={isDirty(section.id)}>
              <span class="h-1.5 w-1.5 rounded-full bg-[var(--color-orange)]" title={t('unsavedIndicator')} />
            </Show>
          </button>
        )}
      </For>
    </nav>
    <p class="m-0 px-5 pt-4 text-[0.85rem] text-[var(--color-text-secondary)]">
      {t(props.current === 'capabilities' ? 'capabilitiesDescription' : 'luaModulesDescription')}
    </p>
    {props.children}
  </TabShell>
);
