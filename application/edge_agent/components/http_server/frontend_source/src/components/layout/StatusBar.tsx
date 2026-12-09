import { Bot, ChevronDown, Globe2, LoaderCircle, LogOut, Monitor, Wifi, WifiOff } from 'lucide-solid';
import { createEffect, createSignal, For, onCleanup, Show, type Component, type JSX } from 'solid-js';
import { currentLocale, LOCALES, setLocale, t, tf } from '../../i18n';
import { appStatus, deviceConnected } from '../../state/config';
import { LanguageSwitcher } from './LanguageSwitcher';

export const Logo: Component<{ class?: string }> = (props) => (
  <svg
    class={props.class ?? 'h-auto w-[6rem]'}
    xmlns="http://www.w3.org/2000/svg"
    viewBox="0 0 686.46 191.26"
  >
    <path
      fill="currentColor"
      d="M274.61 59.98v13.2h-37.7v15.3h34.6v12.2h-34.6v17.5h38.5v13.2h-54.2v-71.4zm23.4 53.8q1.305 2.505 3.45 4.05c1.43 1.03 3.12 1.8 5.05 2.3q2.895.75 6 .75c1.4 0 2.9-.12 4.5-.35q2.4-.345 4.5-1.35c1.4-.67 2.57-1.58 3.5-2.75s1.4-2.65 1.4-4.45c0-1.93-.62-3.5-1.85-4.7s-2.85-2.2-4.85-3-4.27-1.5-6.8-2.1-5.1-1.27-7.7-2c-2.67-.67-5.27-1.48-7.8-2.45s-4.8-2.22-6.8-3.75-3.62-3.45-4.85-5.75-1.85-5.08-1.85-8.35c0-3.67.78-6.85 2.35-9.55q2.355-4.05 6.15-6.75c2.53-1.8 5.4-3.13 8.6-4s6.4-1.3 9.6-1.3c3.73 0 7.32.42 10.75 1.25q5.145 1.245 9.15 4.05c2.67 1.87 4.78 4.25 6.35 7.15s2.35 6.42 2.35 10.55h-15.2c-.13-2.13-.58-3.9-1.35-5.3s-1.78-2.5-3.05-3.3-2.72-1.37-4.35-1.7-3.42-.5-5.35-.5c-1.27 0-2.53.13-3.8.4s-2.42.73-3.45 1.4-1.88 1.5-2.55 2.5-1 2.27-1 3.8c0 1.4.27 2.53.8 3.4q.795 1.305 3.15 2.4c1.57.73 3.73 1.47 6.5 2.2s6.38 1.67 10.85 2.8c1.33.27 3.18.75 5.55 1.45s4.72 1.82 7.05 3.35 4.35 3.58 6.05 6.15 2.55 5.85 2.55 9.85c0 3.27-.63 6.3-1.9 9.1s-3.15 5.22-5.65 7.25c-2.5 2.04-5.6 3.62-9.3 4.75s-7.98 1.7-12.85 1.7c-3.93 0-7.75-.48-11.45-1.45-3.7-.96-6.97-2.48-9.8-4.55s-5.08-4.7-6.75-7.9q-2.505-4.8-2.4-11.4h15.2c0 2.4.43 4.43 1.3 6.1m85.1-53.8q6.705 0 11.4 1.95c3.13 1.3 5.68 3.02 7.65 5.15 1.96 2.13 3.4 4.57 4.3 7.3s1.35 5.57 1.35 8.5-.45 5.68-1.35 8.45-2.33 5.22-4.3 7.35-4.52 3.85-7.65 5.15q-4.695 1.95-11.4 1.95h-16.5v25.6h-15.7v-71.4zm-4.3 33.6c1.8 0 3.53-.13 5.2-.4s3.13-.78 4.4-1.55 2.28-1.85 3.05-3.25 1.15-3.23 1.15-5.5-.38-4.1-1.15-5.5-1.78-2.48-3.05-3.25-2.73-1.28-4.4-1.55-3.4-.4-5.2-.4h-12.2v21.4zm36.06 10.09h24.74v9.18h-24.74z"
    />
    <path
      fill="#e8362d"
      d="M487.08 78.23c-3.09-2.2-6.76-3.29-11.01-3.29-3.63 0-6.73.69-9.31 2.08s-4.7 3.25-6.38 5.59c-1.67 2.34-2.9 5.01-3.7 8.02a36.7 36.7 0 0 0-1.19 9.36c0 3.53.4 6.86 1.19 10.01s2.03 5.9 3.7 8.24 3.81 4.21 6.42 5.59c2.61 1.39 5.72 2.08 9.35 2.08 2.66 0 5.03-.45 7.1-1.34s3.85-2.14 5.36-3.73c1.5-1.59 2.68-3.48 3.53-5.68q1.275-3.3 1.53-7.11h8.08c-.79 7.8-3.43 13.87-7.9 18.21-4.48 4.33-10.6 6.5-18.36 6.5-4.7 0-8.81-.82-12.33-2.47-3.51-1.65-6.43-3.92-8.75-6.81s-4.07-6.3-5.23-10.23q-1.74-5.895-1.74-12.66c0-6.765.62-8.74 1.87-12.7s3.07-7.41 5.48-10.36 5.41-5.27 9.01-6.98c3.6-1.7 7.72-2.56 12.37-2.56 3.17 0 6.18.43 9.01 1.3s5.36 2.14 7.57 3.81c2.21 1.68 4.05 3.77 5.53 6.29 1.47 2.51 2.44 5.42 2.89 8.71h-8.08c-.91-4.39-2.9-7.69-5.99-9.88zm33.87-8.76v54.97h32.13v6.94h-40.21v-61.9h8.08zm65.71 0 23.71 61.9h-8.92l-6.63-18.64h-25.67l-6.8 18.64h-8.25l23.63-61.9h8.92zm5.61 36.33-10.12-28.87h-.17l-10.29 28.87h20.57zm69.53 25.58-13.86-52.02h-.17l-14.02 52.02h-8.42l-15.56-61.9h8.25l11.9 51.5h.17l13.6-51.5h8.76l13.43 51.5h.17l12.33-51.5h8.08l-16.24 61.9zM165.38 113v.06l-.04.54v.04c-1.29 20.81-10.26 39.52-24.09 53.36-15 15-35.69 24.26-58.57 24.26-9.69 0-18.97-1.66-27.6-4.71C24.43 175.72 2.07 147.36.03 113.53c-.01-.15-.03-.32-.03-.47 0-1.27.52-2.42 1.36-3.26s1.98-1.36 3.26-1.36h156.15c1.29 0 2.43.52 3.27 1.36.82.82 1.34 1.96 1.36 3.2zM55.07 37.15v52.87c0 1.27-.52 2.42-1.36 3.26-.82.84-1.98 1.36-3.26 1.36H6.65c-2.54 0-4.61-2.07-4.61-4.61 0-.31.03-.6.08-.88l.13-.49a82.4 82.4 0 0 1 21.86-38.77c7.03-7.03 15.3-12.8 24.47-16.95.03-.01.04-.01.07-.03.54-.24 1.16-.36 1.8-.36 1.27 0 2.43.52 3.26 1.36.84.82 1.36 1.98 1.36 3.26zm108.26 52.87c0 1.27-.52 2.42-1.36 3.26s-2 1.36-3.27 1.36H87.28c-2.54 0-4.61-2.07-4.61-4.61V4.61c0-1.27.52-2.43 1.36-3.27a4.645 4.645 0 0 1 5.06-.98c.14.06.27.13.41.2 14.45 6.65 27.52 15.83 38.64 26.96 15.44 15.44 27.14 34.65 33.58 56.13.03.06.04.13.06.18.46 1.5.88 3.01 1.27 4.53.03.1.06.2.07.31.01.03.01.06.03.08.03.13.07.25.08.38.07.29.1.6.1.91z"
    />
  </svg>
);

type AgentTone = 'idle' | 'running' | 'error' | 'offline' | 'restarting';

const toneDot: Record<AgentTone, string> = {
  idle: 'bg-[var(--color-text-muted)]',
  running: 'bg-[var(--color-green)]',
  error: 'bg-[var(--color-danger)]',
  offline: 'bg-[var(--color-text-muted)]',
  restarting: 'bg-[var(--color-orange)]',
};

const toneText: Record<AgentTone, string> = {
  idle: 'text-[var(--color-text-secondary)]',
  running: 'text-[var(--color-green)]',
  error: 'text-[var(--color-danger)]',
  offline: 'text-[var(--color-text-muted)]',
  restarting: 'text-[var(--color-orange)]',
};

const Pill: Component<{
  tone?: AgentTone;
  icon?: JSX.Element;
  label: string;
  shortLabel?: string;
  title?: string;
  class?: string;
  pulse?: boolean;
}> = (props) => (
  <span
    class={[
      'inline-flex min-w-0 items-center gap-1.5 rounded-full border border-[var(--color-border-subtle)] bg-white/[0.025] px-2 py-1 text-[0.7rem] font-medium',
      toneText[props.tone ?? 'idle'],
      props.class ?? '',
    ].join(' ')}
    title={props.title}
  >
    <Show when={props.icon} fallback={
      <span class={['h-1.5 w-1.5 shrink-0 rounded-full', toneDot[props.tone ?? 'idle'], props.pulse ? 'pulse-dot' : ''].join(' ')} />
    }>
      {props.icon}
    </Show>
    <span class="truncate sm:hidden">{props.shortLabel ?? props.label}</span>
    <span class="hidden truncate sm:inline">{props.label}</span>
  </span>
);

type StatusBarProps = {
  leadingSlot?: JSX.Element;
  onLogout: () => void;
  restarting?: boolean;
  hideModel?: boolean;
};

export const StatusBar: Component<StatusBarProps> = (props) => {
  const [menuOpen, setMenuOpen] = createSignal(false);
  let menuRef: HTMLDivElement | undefined;

  const connected = () => deviceConnected();
  const wifiConnected = () => appStatus()?.wifi_connected === true;
  const internetStatus = () => appStatus()?.network?.internet?.status ?? 'not_checked';
  const queueSize = () => appStatus()?.agent?.queue_size ?? 0;
  const model = () => appStatus()?.llm?.model ?? '';

  const agentTone = (): AgentTone => {
    if (props.restarting) return 'restarting';
    if (!connected() || !appStatus()) return 'offline';
    const state = appStatus()?.agent?.state ?? '';
    if (state === 'Error') return 'error';
    if (state === 'Idle') return 'idle';
    if (state === 'Unavailable') return 'offline';
    return 'running';
  };

  const agentLabel = () => {
    if (props.restarting) return t('agentRestarting') as string;
    const tone = agentTone();
    if (tone === 'offline') return t('agentOffline') as string;
    if (tone === 'error') return t('agentError') as string;
    if (tone === 'running') return t('agentRunning') as string;
    return t('agentIdle') as string;
  };

  const agentShortLabel = () => {
    if (props.restarting) return t('agentRestartingShort') as string;
    const tone = agentTone();
    if (tone === 'offline') return t('agentOfflineShort') as string;
    if (tone === 'error') return t('agentErrorShort') as string;
    if (tone === 'running') return t('agentRunningShort') as string;
    return t('agentIdleShort') as string;
  };

  createEffect(() => {
    if (!menuOpen()) return;
    const onPointerDown = (event: PointerEvent) => {
      if (menuRef?.contains(event.target as Node)) return;
      setMenuOpen(false);
    };
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setMenuOpen(false);
    };
    document.addEventListener('pointerdown', onPointerDown);
    document.addEventListener('keydown', onKeyDown);
    onCleanup(() => {
      document.removeEventListener('pointerdown', onPointerDown);
      document.removeEventListener('keydown', onKeyDown);
    });
  });

  return (
    <header class="sticky top-0 z-40 flex h-14 shrink-0 items-center gap-2 border-b border-[var(--color-border-subtle)] bg-[rgba(10,11,14,0.88)] px-3 backdrop-blur-md sm:gap-3 sm:px-4">
      {props.leadingSlot}
      <a href="#webim" class="flex shrink-0 items-center text-[var(--color-text-primary)] no-underline" aria-label="ESP-Claw">
        <Logo class="h-auto w-[4.4rem] sm:w-[5.4rem]" />
      </a>

      <div class="flex min-w-0 flex-1 items-center gap-1.5">
        <div class="hidden md:block">
          <Pill
            tone={connected() ? 'running' : 'offline'}
            label={t('topbarWebConnected') as string}
            title={connected() ? (t('topbarWebConnected') as string) : (t('topbarWebOffline') as string)}
            pulse={connected()}
          />
        </div>
        <div class="hidden lg:block">
          <Pill
            tone={wifiConnected() ? 'running' : 'offline'}
            icon={
              wifiConnected() ? <Wifi class="h-3.5 w-3.5" /> : <WifiOff class="h-3.5 w-3.5" />
            }
            label={wifiConnected() ? (t('topbarWifi') as string) : (t('topbarWifiOff') as string)}
            title={
              wifiConnected()
                ? internetStatus() === 'not_checked'
                  ? `${t('topbarWifi')} · ${t('topbarInternetUnknown')}`
                  : t('topbarWifi') as string
                : t('topbarWifiOff') as string
            }
          />
        </div>
        <Show when={internetStatus() !== 'not_checked'}>
          <div class="hidden xl:block">
            <Pill
              tone={internetStatus() === 'connected' ? 'running' : 'error'}
              icon={<Globe2 class="h-3.5 w-3.5" />}
              label={t('topbarInternet') as string}
              shortLabel={t('topbarInternet') as string}
              title={internetStatus()}
            />
          </div>
        </Show>
        <Pill
          tone={agentTone()}
          icon={
            props.restarting ? (
              <LoaderCircle class="h-3.5 w-3.5 animate-spin" />
            ) : (
              <Bot class="h-3.5 w-3.5" />
            )
          }
          label={agentLabel()}
          shortLabel={agentShortLabel()}
          title={appStatus()?.agent?.state ?? undefined}
          pulse={agentTone() === 'running'}
        />
        <Show when={model() && !props.hideModel}>
          <span
            class="hidden min-w-0 items-center gap-1.5 text-[0.7rem] text-[var(--color-text-muted)] xl:inline-flex"
            title={`${t('topbarModel')}: ${model()}`}
          >
            <span class="max-w-[11rem] truncate font-mono">{model()}</span>
          </span>
        </Show>
        <Show when={queueSize() > 0}>
          <span
            class="inline-flex shrink-0 items-center rounded-full border border-[rgba(246,173,85,0.25)] bg-[rgba(246,173,85,0.08)] px-2 py-1 text-[0.68rem] font-semibold tabular-nums text-[var(--color-orange)]"
            title={tf('topbarQueue', { count: queueSize() })}
          >
            {queueSize()}
          </span>
        </Show>
      </div>

      <div class="relative flex shrink-0 items-center gap-1.5" ref={menuRef}>
        <div class="hidden sm:block">
          <LanguageSwitcher />
        </div>
        <button
          type="button"
          class="inline-flex h-8 w-8 items-center justify-center rounded-[var(--radius-sm)] text-[var(--color-text-muted)] transition hover:bg-white/[0.05] hover:text-[var(--color-text-primary)]"
          aria-label={t('topbarMenu') as string}
          aria-haspopup="menu"
          aria-expanded={menuOpen()}
          onClick={() => setMenuOpen(!menuOpen())}
        >
          <ChevronDown class={['h-4 w-4 transition-transform', menuOpen() ? 'rotate-180' : ''].join(' ')} />
        </button>
        <Show when={menuOpen()}>
          <div
            class="absolute right-0 top-full z-50 mt-2 w-52 rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] p-1.5 shadow-[0_18px_48px_rgba(0,0,0,0.45)]"
            role="menu"
          >
            <div class="px-2 pb-1 pt-1 text-[0.64rem] font-semibold uppercase tracking-[0.12em] text-[var(--color-text-muted)] sm:hidden">
              {t('topbarLanguage')}
            </div>
            <div class="mb-1 flex gap-1 px-1 sm:hidden">
              <For each={LOCALES}>
                {(locale) => (
                  <button
                    type="button"
                    class={[
                      'flex-1 rounded-[var(--radius-sm)] px-2 py-1 text-[0.75rem]',
                      locale.id === currentLocale()
                        ? 'bg-white/[0.07] text-[var(--color-text-primary)]'
                        : 'text-[var(--color-text-secondary)] hover:bg-white/[0.04]',
                    ].join(' ')}
                    onClick={() => setLocale(locale.id)}
                  >
                    {locale.label}
                  </button>
                )}
              </For>
            </div>
            <div class="mb-1 hidden px-2 py-1 text-[0.7rem] text-[var(--color-text-muted)] sm:block">
              <div class="truncate font-mono text-[var(--color-text-secondary)]">{model() || '—'}</div>
              <div class="mt-0.5">{connected() ? (t('topbarWebConnected') as string) : (t('topbarWebOffline') as string)}</div>
            </div>
            <button
              type="button"
              role="menuitem"
              class="flex w-full items-center gap-2 rounded-[var(--radius-sm)] px-2 py-1.5 text-left text-[0.8rem] text-[var(--color-text-secondary)] transition hover:bg-white/[0.05] hover:text-[var(--color-text-primary)]"
              onClick={() => {
                setMenuOpen(false);
                props.onLogout();
              }}
            >
              <LogOut class="h-4 w-4" />
              {t('authLogout')}
            </button>
          </div>
        </Show>
      </div>
    </header>
  );
};
