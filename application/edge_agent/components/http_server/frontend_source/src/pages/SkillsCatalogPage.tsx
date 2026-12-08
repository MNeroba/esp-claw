import { Copy, RefreshCw, Search, Sparkles } from 'lucide-solid';
import { createMemo, createSignal, For, onMount, Show, type Component } from 'solid-js';

import { fetchSkills, type SkillCatalogItem } from '../api/client';
import { t, tf } from '../i18n';
import { Button } from '../components/ui/Button';
import { EmptyState } from '../components/automations/shared';
import { PageHeader } from '../components/ui/PageHeader';
import { TabShell } from '../components/layout/TabShell';
import { StatusBadge } from '../components/automations/shared';
import { pushToast } from '../state/toast';

type SourceFilter = 'all' | 'system' | 'runtime';

/** Catalog of skills registered on the device. This page is read-only: skill
 *  publication stays behind the existing administrator-approved workflow. */
export const SkillsCatalogPage: Component = () => {
  const [items, setItems] = createSignal<SkillCatalogItem[]>([]);
  const [loading, setLoading] = createSignal(true);
  const [error, setError] = createSignal('');
  const [search, setSearch] = createSignal('');
  const [source, setSource] = createSignal<SourceFilter>('all');

  const load = async () => {
    setLoading(true);
    try {
      setItems(await fetchSkills());
      setError('');
    } catch (e) {
      setError((e as Error).message);
    } finally {
      setLoading(false);
    }
  };

  const visible = createMemo(() => {
    const keyword = search().trim().toLowerCase();
    return items().filter((item) => {
      if (source() !== 'all' && item.mode !== source()) return false;
      if (!keyword) return true;
      return `${item.id} ${item.summary} ${item.cap_groups.join(' ')}`.toLowerCase().includes(keyword);
    });
  });

  const copy = async (value: string) => {
    try {
      await navigator.clipboard.writeText(value);
      pushToast(t('chatCopied') as string, 'success', 1800);
    } catch {
      /* Clipboard can be unavailable on insecure origins. */
    }
  };

  onMount(() => void load());

  return (
    <TabShell>
      <PageHeader
        title={t('skillsTitle') as string}
        description={t('skillsDescription') as string}
        actions={
          <Button size="sm" variant="secondary" onClick={() => void load()} disabled={loading()}>
            <RefreshCw class={loading() ? 'h-4 w-4 animate-spin' : 'h-4 w-4'} />
            {t('automationsRefresh')}
          </Button>
        }
      />
      <div class="flex flex-col gap-2 border-b border-[var(--color-border-subtle)] p-4 sm:flex-row sm:items-center">
        <label class="relative min-w-0 flex-1">
          <Search class="pointer-events-none absolute left-3 top-1/2 h-4 w-4 -translate-y-1/2 text-[var(--color-text-muted)]" />
          <input
            type="search"
            class="w-full pl-9"
            placeholder={t('skillsSearch') as string}
            value={search()}
            onInput={(event) => setSearch(event.currentTarget.value)}
          />
        </label>
        <div class="flex flex-wrap gap-1">
          <For each={[
            ['all', t('skillsFilterAll')],
            ['system', t('skillsFilterSystem')],
            ['runtime', t('skillsFilterRuntime')],
          ] as const}>
            {([value, label]) => (
              <Button
                size="xs"
                variant={source() === value ? 'secondary' : 'ghost'}
                active={source() === value}
                onClick={() => setSource(value)}
              >
                {label}
              </Button>
            )}
          </For>
        </div>
      </div>

      <Show when={error()}>
        <div class="p-4">
          <p role="alert" class="m-0 text-[0.82rem] text-[var(--color-danger)]">{error()}</p>
        </div>
      </Show>

      <Show when={!loading()} fallback={<p class="p-6 text-sm text-[var(--color-text-muted)]">{t('statusLoading')}</p>}>
        <Show
          when={visible().length > 0}
          fallback={<div class="p-4"><EmptyState>{t('skillsEmpty')}</EmptyState></div>}
        >
          <div class="grid gap-2 p-4 md:grid-cols-2 xl:grid-cols-3">
            <For each={visible()}>
              {(skill) => (
                <article class="flex min-w-0 flex-col rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-surface)] p-3">
                  <div class="flex items-start justify-between gap-2">
                    <div class="min-w-0">
                      <h3 class="m-0 truncate text-[0.9rem] font-semibold">{skill.id}</h3>
                      <p class="m-0 mt-1 line-clamp-3 text-[0.76rem] leading-snug text-[var(--color-text-secondary)]">
                        {skill.summary || (t('skillsNoSummary') as string)}
                      </p>
                    </div>
                    <span class="flex shrink-0 items-center">
                      <StatusBadge
                        label={
                          skill.mode === 'runtime'
                            ? (t('skillsRuntime') as string)
                            : (t('skillsSystem') as string)
                        }
                        tone={skill.mode === 'runtime' ? 'warn' : 'muted'}
                      />
                    </span>
                  </div>
                  <Show when={skill.cap_groups.length > 0}>
                    <div class="mt-2 flex flex-wrap gap-1">
                      <For each={skill.cap_groups}>
                        {(group) => <StatusBadge label={group} tone="neutral" />}
                      </For>
                    </div>
                  </Show>
                  <div class="mt-2 flex items-center justify-between gap-2 border-t border-[var(--color-border-subtle)] pt-2">
                    <span class="min-w-0 truncate font-mono text-[0.66rem] text-[var(--color-text-muted)]" title={skill.file}>
                      {skill.file || '—'}
                    </span>
                    <button
                      type="button"
                      class="inline-flex h-6 w-6 shrink-0 items-center justify-center rounded text-[var(--color-text-muted)] hover:bg-white/[0.05] hover:text-[var(--color-text-primary)]"
                      aria-label={t('chatCopy') as string}
                      onClick={() => void copy(skill.id)}
                    >
                      <Copy class="h-3.5 w-3.5" />
                    </button>
                  </div>
                </article>
              )}
            </For>
          </div>
        </Show>
      </Show>
      <div class="border-t border-[var(--color-border-subtle)] px-4 py-2 text-[0.68rem] text-[var(--color-text-muted)]">
        {tf('skillsCount', { count: visible().length, total: items().length })}
      </div>
    </TabShell>
  );
};
