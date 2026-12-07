import { Index, Show, type Component, type JSX } from 'solid-js';
import { ProgressBar } from './primitives';
import { TONE_TEXT, type Tone } from '../../utils/status';

export type KpiItem = {
  label: string;
  value: JSX.Element | string;
  /** Colour of the value; `neutral` keeps the primary text colour. */
  tone?: Tone;
  /** Fill level for the progress bar; `null` hides the bar. */
  percent?: number | null;
  barTone?: Tone;
  hint?: JSX.Element;
};

/**
 * The six page KPIs (CPU, internal RAM, PSRAM, storage, Wi-Fi, uptime).
 * `<Index>` keeps the six cards mounted between refresh ticks, so only the
 * text nodes and bar widths update.
 */
export const KpiRow: Component<{ items: KpiItem[] }> = (props) => (
  <div class="grid grid-cols-2 gap-2 sm:grid-cols-3 xl:grid-cols-6">
    <Index each={props.items}>
      {(item) => (
        <div class="min-w-0 rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-surface)] px-3 py-2.5">
          <div class="truncate text-[0.7rem] font-medium leading-tight text-[var(--color-text-secondary)]">
            {item().label}
          </div>
          <div
            class={[
              'mt-0.5 truncate text-[1.05rem] font-semibold leading-tight tabular-nums',
              TONE_TEXT[item().tone ?? 'neutral'],
            ].join(' ')}
          >
            {item().value}
          </div>
          <Show when={item().hint}>
            <div class="mt-1 text-[0.66rem] leading-tight text-[var(--color-text-secondary)]">{item().hint}</div>
          </Show>
          <Show when={item().percent !== null && item().percent !== undefined}>
            <ProgressBar
              class="mt-1.5"
              value={item().percent}
              tone={item().barTone ?? item().tone ?? 'neutral'}
              label={item().label}
            />
          </Show>
        </div>
      )}
    </Index>
  </div>
);
