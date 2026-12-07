/**
 * Layout primitives for the System Status page.
 *
 * The grid is container-driven (`repeat(auto-fit, minmax(260px, 1fr))`): three
 * columns on a wide page, two on a tablet and one on a phone. Values are never
 * broken mid-number: numeric values are nowrap, identifiers get their own
 * horizontal scroll container, and long free text wraps at word boundaries.
 */
import { Show, type Component, type JSX } from 'solid-js';
import { TONE_BAR, TONE_CALLOUT, TONE_DOT, TONE_STATUS_TEXT, TONE_TEXT, type Tone } from '../../utils/status';

export const InfoGrid: Component<{ children: JSX.Element; class?: string }> = (props) => (
  <div class={['status-grid', props.class ?? ''].filter(Boolean).join(' ')}>{props.children}</div>
);

type InfoCardProps = {
  label: string;
  value: JSX.Element | string;
  hint?: JSX.Element | string;
  /** Colour of the value text. */
  tone?: Tone;
  hintTone?: Tone;
  mono?: boolean;
  nowrap?: boolean;
  /** `2` spans two grid columns, `'full'` spans the whole section. */
  span?: 2 | 'full';
  class?: string;
};

export const InfoCard: Component<InfoCardProps> = (props) => (
  <div
    class={[
      'min-w-0 rounded-[var(--radius-sm)] bg-white/[0.02] px-3 py-2',
      props.span === 2 ? 'status-span-2' : '',
      props.span === 'full' ? 'status-span-full' : '',
      props.class ?? '',
    ]
      .filter(Boolean)
      .join(' ')}
  >
    <div class="text-[0.7rem] leading-tight text-[var(--color-text-secondary)]">{props.label}</div>
    <div
      class={[
        'mt-0.5 text-[0.86rem] font-medium leading-snug',
        'tabular-nums',
        props.mono ? 'font-mono text-[0.8rem]' : '',
        props.nowrap ? 'whitespace-nowrap' : '',
        TONE_TEXT[props.tone ?? 'neutral'],
      ]
        .filter(Boolean)
        .join(' ')}
    >
      {props.value}
    </div>
    <Show when={props.hint}>
      <div
        class={[
          'mt-0.5 text-[0.7rem] leading-tight status-wrap',
          TONE_STATUS_TEXT[props.hintTone ?? 'neutral'],
        ].join(' ')}
      >
        {props.hint}
      </div>
    </Show>
  </div>
);

/** Technical identifier (model id, partition label, path): monospace and
 * scrollable instead of breaking in the middle of a token. */
export const Identifier: Component<{ value: string; class?: string }> = (props) => (
  <span
    class={['block overflow-x-auto whitespace-nowrap font-mono text-[0.8rem]', props.class ?? ''].join(' ')}
    title={props.value}
  >
    {props.value}
  </span>
);

export const ProgressBar: Component<{
  value: number | null | undefined;
  tone?: Tone;
  label?: string;
  class?: string;
}> = (props) => {
  const percent = () => {
    const value = props.value;
    if (value === null || value === undefined || !Number.isFinite(value)) return null;
    return Math.max(0, Math.min(100, value));
  };
  return (
    <Show when={percent() !== null}>
      <div
        class={['h-1.5 w-full overflow-hidden rounded-full bg-white/10', props.class ?? ''].filter(Boolean).join(' ')}
        role="progressbar"
        aria-valuemin={0}
        aria-valuemax={100}
        aria-valuenow={percent() ?? undefined}
        aria-label={props.label}
      >
        <div
          class={['h-full rounded-full transition-[width] duration-300', TONE_BAR[props.tone ?? 'neutral']].join(' ')}
          style={{ width: `${percent() ?? 0}%` }}
        />
      </div>
    </Show>
  );
};

/** Dot + short label, used for states (services, partitions, requests). */
export const StatusText: Component<{ label: string; tone?: Tone; class?: string }> = (props) => (
  <span
    class={[
      'inline-flex min-w-0 items-center gap-1.5 text-[0.75rem] font-medium whitespace-nowrap',
      TONE_STATUS_TEXT[props.tone ?? 'neutral'],
      props.class ?? '',
    ]
      .filter(Boolean)
      .join(' ')}
  >
    <span class={['h-1.5 w-1.5 shrink-0 rounded-full', TONE_DOT[props.tone ?? 'neutral']].join(' ')} aria-hidden="true" />
    {props.label}
  </span>
);

/** A compact inline group of label/value pairs inside one card. */
export const StatList: Component<{
  items: { label: string; value: string; tone?: Tone }[];
  class?: string;
}> = (props) => (
  <div class={['flex flex-wrap gap-x-4 gap-y-1', props.class ?? ''].filter(Boolean).join(' ')}>
    {props.items.map((item) => (
      <span class="inline-flex items-baseline gap-1.5 whitespace-nowrap">
        <span class="text-[0.7rem] text-[var(--color-text-muted)]">{item.label}</span>
        <span class={['text-[0.82rem] font-medium tabular-nums', TONE_TEXT[item.tone ?? 'neutral']].join(' ')}>
          {item.value}
        </span>
      </span>
    ))}
  </div>
);

/** Full-width callout for long messages (safe errors, warnings). */
export const Callout: Component<{ children: JSX.Element; tone?: Tone; class?: string }> = (props) => (
  <div
    class={[
      'status-span-full rounded-[var(--radius-sm)] border px-3 py-2 text-[0.78rem] leading-relaxed status-wrap',
      TONE_CALLOUT[props.tone ?? 'neutral'],
      props.class ?? '',
    ].join(' ')}
  >
    {props.children}
  </div>
);
