import { createMemo, For, Show, type Component } from 'solid-js';
import { t, type TKey } from '../../i18n';
import type { IndicatorStatus } from '../../api/client';
import { Button } from '../ui/Button';
import { SelectInput } from '../ui/FormField';
import {
  decodeIndicator, encodeIndicator, indicatorDefault, INDICATOR_DEFAULT,
  INDICATOR_PHASES, type IndicatorConfig, type IndicatorMode, type IndicatorPhase,
} from '../../utils/indicator';

const PHASE_LABELS: Record<IndicatorPhase, TKey> = {
  boot: 'indicatorPhaseBoot', offline: 'indicatorPhaseOffline', idle: 'indicatorPhaseIdle',
  context: 'indicatorPhaseContext', llm: 'indicatorPhaseLlm', tool: 'indicatorPhaseTool',
  error: 'indicatorPhaseError',
};
const RESULT_LABELS: Record<string, TKey> = {
  off: 'indicatorStatusOff', ok: 'indicatorStatusOk', conflict: 'indicatorStatusConflict',
  error: 'indicatorStatusError', config_error: 'indicatorStatusConfigError',
  pending: 'indicatorStatusPending',
};

type Props = {
  value: string;
  onChange: (value: string) => void;
  disabled?: boolean;
  status?: IndicatorStatus | null;
};

const ColorField: Component<{
  label: string;
  value: string;
  disabled?: boolean;
  onChange: (value: string) => void;
}> = (props) => (
  <label class="flex min-w-0 items-center justify-between gap-3 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] px-3 py-2">
    <span class="text-[0.8rem] text-[var(--color-text-secondary)]">{props.label}</span>
    <div class="flex shrink-0 items-center gap-2">
      <code class="text-xs text-[var(--color-text-muted)]">{props.value.toUpperCase()}</code>
      <input type="color" class="h-8 w-10 cursor-pointer p-0.5"
        value={props.value} disabled={props.disabled}
        onInput={(event) => props.onChange(event.currentTarget.value)}
      />
    </div>
  </label>
);

export const IndicatorSettings: Component<Props> = (props) => {
  const config = createMemo(() => decodeIndicator(props.value) ?? indicatorDefault());
  const patch = (change: Partial<IndicatorConfig>) =>
    props.onChange(encodeIndicator({ ...config(), ...change }));
  const actualColor = () => {
    const rgb = props.status?.rgb;
    return typeof rgb === 'number' && Number.isInteger(rgb) && rgb >= 0 && rgb <= 0xffffff
      ? '#' + rgb.toString(16).padStart(6, '0') : null;
  };
  const phaseLabel = () => PHASE_LABELS[props.status?.phase as IndicatorPhase] ?? 'statusNoData';
  const resultLabel = () => RESULT_LABELS[props.status?.result ?? ''] ?? 'statusNoData';

  return (
    <div class="flex flex-col gap-3 pt-3">
      <div class="flex flex-wrap items-center gap-3 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] px-3 py-2.5">
        <span class="h-5 w-5 shrink-0 rounded-full border border-[var(--color-border-strong)]"
          style={{ background: actualColor() ?? 'transparent' }} aria-hidden="true" />
        <div class="min-w-0 flex-1 text-[0.8rem]">
          <div class="font-medium">{t('indicatorLastSample')}: {t(resultLabel())}</div>
          <div class="text-[0.72rem] text-[var(--color-text-secondary)]">{t(phaseLabel())}</div>
        </div>
        <span class="text-xs text-[var(--color-text-muted)]">WS2812 · GPIO38</span>
      </div>
      <SelectInput
        label={t('indicatorMode')}
        value={config().mode}
        disabled={props.disabled}
        onChange={(event) => patch({ mode: event.currentTarget.value as IndicatorMode })}
      >
        <option value="off">{t('indicatorOff')}</option>
        <option value="auto">{t('indicatorAuto')}</option>
        <option value="manual">{t('indicatorManual')}</option>
      </SelectInput>
      <Show when={config().mode !== 'off'}>
        <label class="flex max-w-xl flex-col gap-2">
          <div class="flex items-center justify-between gap-2">
            <span>{t('indicatorBrightness')}</span>
            <span class="tabular-nums text-[var(--color-text-primary)]">{config().brightness}%</span>
          </div>
          <input type="range" min="0" max="100" step="1" class="px-0"
            value={config().brightness} disabled={props.disabled}
            onInput={(event) => patch({ brightness: Number(event.currentTarget.value) })}
          />
        </label>
      </Show>
      <Show when={config().mode === 'manual'}>
        <div class="max-w-xl">
          <ColorField label={t('indicatorColor')} value={config().manual} disabled={props.disabled}
            onChange={(manual) => patch({ manual })} />
        </div>
      </Show>
      <Show when={config().mode === 'auto'}>
        <div class="grid gap-2 sm:grid-cols-2">
          <For each={INDICATOR_PHASES}>
            {(phase) => <ColorField label={t(PHASE_LABELS[phase])} value={config().palette[phase]}
              disabled={props.disabled}
              onChange={(color) => patch({ palette: { ...config().palette, [phase]: color } })}
            />}
          </For>
        </div>
      </Show>
      <p class="m-0 max-w-3xl text-[0.78rem] leading-relaxed text-[var(--color-text-secondary)]">{t('indicatorHelp')}</p>
      <div class="flex">
        <Button size="sm" variant="secondary" disabled={props.disabled}
          onClick={() => props.onChange(INDICATOR_DEFAULT)}>{t('indicatorDefaults')}</Button>
      </div>
    </div>
  );
};
