import { createMemo, createSignal, For, onMount, Show, type Component } from 'solid-js';

import {
  fetchTelegramIntegration,
  refreshTelegramCommands,
  type TelegramCommand,
  type TelegramIntegration,
  type TelegramRegistrationInfo,
  type TelegramRegistrationScopes,
} from '../../api/client';
import { currentLocale, t, tf, type TKey } from '../../i18n';
import { pushToast } from '../../state/toast';
import { Banner } from '../ui/Banner';
import { Button } from '../ui/Button';

/* Registration timestamps are device uptime milliseconds. They are rendered as
 * "time after boot" and never converted to a wall-clock date: the page has no
 * trustworthy uptime/clock pair to derive an age from. */

const SCOPES: { id: keyof TelegramRegistrationScopes; labelKey: TKey }[] = [
  { id: 'default', labelKey: 'tgScopeDefault' },
  { id: 'ru', labelKey: 'tgScopeRu' },
  { id: 'en', labelKey: 'tgScopeEn' },
  { id: 'chat', labelKey: 'tgScopeChat' },
];

/** The device sends the English category label; normalize so both the label
 *  ("Dialogs") and a raw enum token ("dialog") resolve. */
const CATEGORY_KEYS: Record<string, TKey> = {
  core: 'tgCategoryCore',
  basics: 'tgCategoryCore',
  dialog: 'tgCategoryDialog',
  dialogs: 'tgCategoryDialog',
  llm: 'tgCategoryLlm',
  model: 'tgCategoryLlm',
  memory: 'tgCategoryMemory',
  skill: 'tgCategorySkills',
  skills: 'tgCategorySkills',
  scheduler: 'tgCategoryScheduler',
  tasks: 'tgCategoryScheduler',
  file: 'tgCategoryFiles',
  files: 'tgCategoryFiles',
  system: 'tgCategorySystem',
};

/** Telegram bot tokens look like `123456789:AA...`; keep them out of the page
 *  even when a firmware error embeds the request URL or the raw token. */
const BOT_TOKEN_IN_URL_PATTERN = /bot\d{4,}:[A-Za-z0-9_-]{8,}/g;
const BOT_TOKEN_PATTERN = /\b\d{6,}:[A-Za-z0-9_-]{25,}\b/g;
const MAX_ERROR_LENGTH = 180;
const EMPTY = '';

type CategoryGroup = {
  key: string;
  raw: string;
  commands: TelegramCommand[];
};

function isRunningValue(running: string | boolean | null | undefined): boolean | null {
  if (running === true || running === 'true') return true;
  if (running === false || running === 'false') return false;
  return null;
}

function registrationStateLabel(state: string | null | undefined): string {
  switch (state) {
    case 'ok':
      return t('tgRegistrationOk') as string;
    case 'pending':
      return t('tgRegistrationPending') as string;
    case 'failed':
      return t('tgRegistrationFailed') as string;
    case 'disabled':
      return t('tgRegistrationDisabled') as string;
    default:
      return t('tgRegistrationUnknown') as string;
  }
}

function registrationStateTone(state: string | null | undefined): string {
  switch (state) {
    case 'ok':
      return 'border-[rgba(104,211,145,0.3)] bg-[var(--color-green-dim)] text-[var(--color-green)]';
    case 'failed':
      return 'border-[var(--color-border-accent)] bg-[var(--color-accent-dim)] text-[var(--color-danger)]';
    default:
      return 'border-[var(--color-border-subtle)] bg-white/[0.04] text-[var(--color-text-secondary)]';
  }
}

function pickLocalized(ru: string | null | undefined, en: string | null | undefined): string {
  const preferRu = currentLocale() === 'ru';
  const preferred = preferRu ? ru : en;
  const fallback = preferRu ? en : ru;
  return preferred?.trim() || fallback?.trim() || EMPTY;
}

function formatUptimeDuration(uptimeMs: number): string {
  const totalSeconds = Math.max(0, Math.floor(uptimeMs / 1000));
  const days = Math.floor(totalSeconds / 86400);
  const hours = Math.floor((totalSeconds % 86400) / 3600);
  const minutes = Math.floor((totalSeconds % 3600) / 60);
  const seconds = totalSeconds % 60;
  const parts: string[] = [];

  if (days > 0) parts.push(tf('tgDurationDays', { value: days }));
  if (hours > 0) parts.push(tf('tgDurationHours', { value: hours }));
  if (minutes > 0) parts.push(tf('tgDurationMinutes', { value: minutes }));
  if (seconds > 0 || parts.length === 0) {
    parts.push(tf('tgDurationSeconds', { value: seconds }));
  }
  return parts.slice(0, 2).join(' ');
}

function formatRegistrationTime(uptimeMs: number | null | undefined): string {
  const value = typeof uptimeMs === 'number' && Number.isFinite(uptimeMs) ? uptimeMs : 0;
  if (value <= 0) return t('tgNever') as string;
  return tf('tgUptimeAfterBoot', { duration: formatUptimeDuration(value) });
}

function redactSecrets(text: string): string {
  return text
    .replace(BOT_TOKEN_IN_URL_PATTERN, 'bot<redacted>')
    .replace(BOT_TOKEN_PATTERN, '<redacted>');
}

function cleanError(text: string): string {
  return redactSecrets(text).replace(/\s+/g, ' ').trim();
}

function truncate(text: string, max = MAX_ERROR_LENGTH): string {
  if (text.length <= max) return text;
  return `${text.slice(0, max - 1).trimEnd()}…`;
}

/** Device errors may embed the Bot API URL (and therefore the bot token), so
 *  every message shown or toasted goes through redaction first. */
function safeErrorMessage(err: unknown, fallback: string): string {
  const message = err instanceof Error ? err.message : typeof err === 'string' ? err : '';
  const cleaned = truncate(cleanError(message));
  return cleaned || fallback;
}

function categoryLabel(group: CategoryGroup): string {
  const key = CATEGORY_KEYS[group.key];
  if (key) return t(key) as string;
  return group.raw || (t('tgCategoryOther') as string);
}

function commandUsage(command: TelegramCommand): string {
  const args = pickLocalized(command.args_ru, command.args_en);
  return args ? `/${command.id} ${args}` : `/${command.id}`;
}

export const TelegramCommandMenu: Component = () => {
  const [status, setStatus] = createSignal<TelegramIntegration | null>(null);
  const [loading, setLoading] = createSignal(true);
  const [refreshing, setRefreshing] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);

  const load = async () => {
    setError(null);
    try {
      setStatus(await fetchTelegramIntegration());
    } catch (err) {
      setError(safeErrorMessage(err, t('tgCommandsLoadError') as string));
    } finally {
      setLoading(false);
    }
  };

  onMount(() => {
    void load();
  });

  const commands = () => status()?.commands ?? [];
  const registrationInfo = () => status()?.registration ?? null;

  const groups = createMemo<CategoryGroup[]>(() => {
    const byCategory = new Map<string, CategoryGroup>();
    for (const command of commands()) {
      const raw = (command.category ?? '').trim();
      const key = raw.toLowerCase();
      const existing = byCategory.get(key);
      if (existing) {
        existing.commands.push(command);
        continue;
      }
      byCategory.set(key, { key, raw, commands: [command] });
    }
    return Array.from(byCategory.values());
  });

  const handleRefresh = async () => {
    if (refreshing()) return;
    setRefreshing(true);
    try {
      const result = await refreshTelegramCommands();
      if (result?.ok === false) throw new Error(t('tgCommandsRefreshError') as string);
      pushToast(t('tgCommandsRefreshSuccess') as string, 'success');
    } catch (err) {
      pushToast(safeErrorMessage(err, t('tgCommandsRefreshError') as string), 'error', 5000);
    } finally {
      // Re-read the registration status in both outcomes: the device may have
      // recorded the failed attempt and its error text.
      await load();
      setRefreshing(false);
    }
  };

  const runningLabel = () => {
    const running = isRunningValue(status()?.running);
    if (running === null) return null;
    return running ? (t('tgCommandsRunning') as string) : (t('tgCommandsStopped') as string);
  };

  const lastError = (registration: TelegramRegistrationInfo) =>
    cleanError(registration.last_error ?? '');

  return (
    <section class="border-t border-[var(--color-border-subtle)] px-5 py-5">
      <div class="mb-4 flex flex-wrap items-start justify-between gap-3 border-b border-[var(--color-border-subtle)] pb-3">
        <div class="min-w-0">
          <h2 class="m-0 text-[0.95rem] font-semibold text-[var(--color-text-primary)]">
            {t('tgCommandsTitle')}
          </h2>
          <p class="m-0 mt-1 text-xs text-[var(--color-text-muted)]">{t('tgCommandsHint')}</p>
        </div>
        <Button
          size="sm"
          variant="secondary"
          disabled={refreshing()}
          onClick={() => void handleRefresh()}
        >
          {refreshing() ? t('tgCommandsRefreshing') : t('tgCommandsRefresh')}
        </Button>
      </div>

      <Show when={error()}>
        <div class="mb-3">
          <Banner kind="error" message={error() ?? undefined} />
        </div>
      </Show>

      <Show when={registrationInfo()}>
        {(registration) => (
          <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] p-3.5 sm:p-4">
            <div class="flex flex-wrap items-center gap-x-3 gap-y-2">
              <span
                class={[
                  'inline-flex items-center rounded-full border px-2 py-0.5 text-[0.7rem] font-medium',
                  registrationStateTone(registration().state),
                ].join(' ')}
              >
                {registrationStateLabel(registration().state)}
              </span>

              <Show when={status()?.bot_username}>
                <span
                  class="font-mono text-xs text-[var(--color-text-secondary)]"
                  title={t('tgCommandsBot') as string}
                >
                  @{status()?.bot_username}
                </span>
              </Show>

              <Show when={runningLabel()}>
                <span class="inline-flex items-center gap-1.5 text-xs text-[var(--color-text-muted)]">
                  <span
                    class={[
                      'h-1.5 w-1.5 rounded-full',
                      isRunningValue(status()?.running)
                        ? 'bg-[var(--color-green)]'
                        : 'bg-[var(--color-text-muted)]',
                    ].join(' ')}
                  />
                  {runningLabel()}
                </span>
              </Show>

              <span class="ml-auto text-xs text-[var(--color-text-muted)]">
                {tf('tgCommandsCount', { count: commands().length })}
              </span>
            </div>

            <dl class="mt-3 grid gap-x-4 gap-y-2 text-xs sm:grid-cols-3">
              <div class="min-w-0">
                <dt class="text-[var(--color-text-muted)]">{t('tgCommandsLastSuccess')}</dt>
                <dd class="m-0 font-mono text-[0.72rem] text-[var(--color-text-secondary)]">
                  {formatRegistrationTime(registration().last_success_ms)}
                </dd>
              </div>
              <div class="min-w-0">
                <dt class="text-[var(--color-text-muted)]">{t('tgCommandsLastAttempt')}</dt>
                <dd class="m-0 font-mono text-[0.72rem] text-[var(--color-text-secondary)]">
                  {formatRegistrationTime(registration().last_attempt_ms)}
                </dd>
              </div>
              <div class="min-w-0">
                <dt class="text-[var(--color-text-muted)]">{t('tgCommandsAttempts')}</dt>
                <dd class="m-0 font-mono text-[0.72rem] text-[var(--color-text-secondary)]">
                  {registration().attempts ?? 0}
                </dd>
              </div>
            </dl>

            <Show when={registration().scopes}>
              <div class="mt-3 flex flex-wrap items-center gap-1.5">
                <span class="mr-1 text-[0.7rem] text-[var(--color-text-muted)]">
                  {t('tgCommandsScopes')}
                </span>
                <For each={SCOPES}>
                  {(scope) => {
                    const active = () => registration().scopes?.[scope.id] === true;
                    return (
                      <span
                        class={[
                          'inline-flex items-center rounded-full border px-2 py-0.5 font-mono text-[0.68rem]',
                          active()
                            ? 'border-[rgba(104,211,145,0.25)] bg-[var(--color-green-dim)] text-[var(--color-green)]'
                            : 'border-[var(--color-border-subtle)] bg-white/[0.02] text-[var(--color-text-muted)]',
                        ].join(' ')}
                      >
                        {t(scope.labelKey)}
                      </span>
                    );
                  }}
                </For>
              </div>
            </Show>

            <Show when={lastError(registration())}>
              {(message) => (
                <div class="mt-3 rounded-[var(--radius-sm)] border border-[rgba(248,113,113,0.2)] bg-[var(--color-accent-dim)] px-2.5 py-2">
                  <p class="m-0 text-[0.7rem] font-semibold uppercase tracking-[0.06em] text-[var(--color-danger)]">
                    {t('tgCommandsLastError')}
                  </p>
                  <p
                    class="m-0 mt-1 truncate font-mono text-[0.72rem] text-[var(--color-text-secondary)]"
                    title={message()}
                  >
                    {truncate(message())}
                  </p>
                </div>
              )}
            </Show>
          </div>
        )}
      </Show>

      <Show when={loading()}>
        <p class="mt-3 text-xs text-[var(--color-text-muted)]">{t('statusLoading')}</p>
      </Show>

      <Show when={!loading() && commands().length === 0 && !error()}>
        <p class="mt-3 text-xs text-[var(--color-text-muted)]">{t('tgCommandsEmpty')}</p>
      </Show>

      <Show when={commands().length > 0}>
        <div class="mt-3 max-h-80 overflow-y-auto overscroll-contain rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)]/60">
          <For each={groups()}>
            {(group) => (
              <div>
                <div class="sticky top-0 z-10 flex items-center justify-between gap-2 border-b border-[var(--color-border-subtle)] bg-[var(--color-bg-card)]/95 px-3 py-2 backdrop-blur">
                  <span class="text-[0.7rem] font-semibold uppercase tracking-[0.08em] text-[var(--color-accent-soft)]">
                    {categoryLabel(group)}
                  </span>
                  <span class="text-[0.68rem] text-[var(--color-text-muted)]">
                    {group.commands.length}
                  </span>
                </div>
                <For each={group.commands}>
                  {(command) => (
                    <div class="flex flex-wrap items-baseline gap-x-2 gap-y-0.5 border-b border-[var(--color-border-subtle)] px-3 py-2 last:border-b-0">
                      <code class="min-w-0 break-words font-mono text-[0.76rem] text-[var(--color-text-primary)]">
                        {commandUsage(command)}
                      </code>

                      <Show when={command.needs_confirm}>
                        <span class="rounded-full border border-[var(--color-border-accent)] bg-[var(--color-accent-dim)] px-1.5 py-px text-[0.65rem] text-[var(--color-accent-soft)]">
                          {t('tgCommandsConfirm')}
                        </span>
                      </Show>

                      <span
                        class={[
                          'min-w-0 basis-full text-[0.76rem] sm:flex-1 sm:basis-auto',
                          command.available === false
                            ? 'text-[var(--color-text-muted)]'
                            : 'text-[var(--color-text-secondary)]',
                        ].join(' ')}
                      >
                        {pickLocalized(command.description_ru, command.description_en)}
                        <Show when={command.available === false}>
                          <span class="ml-1 text-[var(--color-text-muted)]">
                            ({t('tgCommandsUnavailable')})
                          </span>
                        </Show>
                      </span>
                    </div>
                  )}
                </For>
              </div>
            )}
          </For>
        </div>
      </Show>
    </section>
  );
};
