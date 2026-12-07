/**
 * Memory section: two independent blocks (internal RAM and PSRAM).
 *
 * Each block reports the same heap metrics plus a fragmentation *estimate*
 * (clearly labelled as such), with its own usage bar. PSRAM also explains why
 * the physical chip capacity is larger than the registered dynamic heap.
 */
import { Show, type Component } from 'solid-js';
import { t, type TKey } from '../../i18n';
import type { MemoryMetrics, PsramMetrics } from '../../api/client';
import { difference, formatBytes, formatPercent, percentOf } from '../../utils/format';
import { usageTone } from '../../utils/status';
import { InfoCard, InfoGrid, ProgressBar } from './primitives';

const tr = (key: TKey) => t(key) as string;

function usagePercent(metrics: MemoryMetrics | null | undefined): number | null {
  if (!metrics) return null;
  return metrics.used_percent ?? percentOf(metrics.used_bytes, metrics.total_bytes);
}

function heapTotal(metrics: MemoryMetrics | null | undefined): number | null | undefined {
  return metrics?.heap_registered_bytes ?? metrics?.total_bytes;
}

const MemoryHeader: Component<{ title: string; percent: number | null }> = (props) => (
  <div class="flex flex-wrap items-center justify-between gap-2">
    <h4 class="m-0 text-[0.85rem] font-semibold text-[var(--color-text-primary)]">{props.title}</h4>
    <div class="flex flex-1 items-center justify-end gap-2 sm:flex-none">
      <span class="text-[0.8rem] font-medium tabular-nums text-[var(--color-text-primary)]">
        {formatPercent(props.percent)}
      </span>
      <ProgressBar class="w-24" value={props.percent} tone={usageTone(props.percent)} label={props.title} />
    </div>
  </div>
);

const FragmentationCard: Component<{ metrics: MemoryMetrics | null | undefined }> = (props) => {
  const warning = () => props.metrics?.fragmentation_warning;
  const hint = () =>
    warning() === true
      ? tr('statusFragmentationHigh')
      : warning() === false
        ? tr('statusNoWarnings')
        : tr('statusNoData');
  return (
    <InfoCard
      label={tr('statusFragmentationEstimate')}
      value={formatPercent(props.metrics?.fragmentation_percent)}
      hint={hint()}
      hintTone={warning() === true ? 'warn' : 'neutral'}
    />
  );
};

const InternalBlock: Component<{ metrics: () => MemoryMetrics | null | undefined }> = (props) => {
  const percent = () => usagePercent(props.metrics());
  return (
    <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.015] p-3">
      <MemoryHeader title={tr('statusRam')} percent={percent()} />
      <InfoGrid class="mt-3">
        <InfoCard label={tr('statusHeapRegistered')} value={formatBytes(heapTotal(props.metrics()))} />
        <InfoCard label={tr('statusUsed')} value={formatBytes(props.metrics()?.used_bytes)} />
        <InfoCard label={tr('statusFree')} value={formatBytes(props.metrics()?.free_bytes)} />
        <InfoCard label={tr('statusMinFree')} value={formatBytes(props.metrics()?.minimum_free_bytes)} />
        <InfoCard label={tr('statusLargestBlock')} value={formatBytes(props.metrics()?.largest_free_block_bytes)} />
        <InfoCard label={tr('statusUsage')} value={formatPercent(percent())} />
        <FragmentationCard metrics={props.metrics()} />
      </InfoGrid>
    </div>
  );
};

const PsramBlock: Component<{ metrics: () => PsramMetrics | null | undefined }> = (props) => {
  // A missing psram object (older firmware) means "not available", not "zero".
  const available = () => {
    const metrics = props.metrics();
    return metrics != null && metrics.available !== false;
  };
  const percent = () => usagePercent(props.metrics());
  const outside = () => {
    const metrics = props.metrics();
    if (!metrics) return null;
    return metrics.outside_heap_bytes ?? difference(metrics.physical_total_bytes, heapTotal(metrics));
  };
  const showNote = () => props.metrics()?.physical_total_bytes != null && heapTotal(props.metrics()) != null;
  return (
    <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.015] p-3">
      <MemoryHeader title={tr('statusPsram')} percent={available() ? percent() : null} />
      <Show
        when={available()}
        fallback={
          <p class="m-0 mt-3 text-[0.8rem] leading-relaxed text-[var(--color-text-secondary)]">
            {tr('statusPsramUnavailable')}
          </p>
        }
      >
        <InfoGrid class="mt-3">
          <InfoCard label={tr('statusPhysicalCapacity')} value={formatBytes(props.metrics()?.physical_total_bytes)} />
          <InfoCard label={tr('statusHeapRegistered')} value={formatBytes(heapTotal(props.metrics()))} />
          <InfoCard label={tr('statusUsed')} value={formatBytes(props.metrics()?.used_bytes)} />
          <InfoCard label={tr('statusFree')} value={formatBytes(props.metrics()?.free_bytes)} />
          <InfoCard label={tr('statusMinFree')} value={formatBytes(props.metrics()?.minimum_free_bytes)} />
          <InfoCard label={tr('statusLargestBlock')} value={formatBytes(props.metrics()?.largest_free_block_bytes)} />
          <InfoCard label={tr('statusUsage')} value={formatPercent(percent())} />
          <FragmentationCard metrics={props.metrics()} />
          <Show when={showNote()}>
            <p class="status-span-full m-0 text-[0.72rem] leading-relaxed text-[var(--color-text-secondary)] status-wrap">
              {tr('statusPsramHeapNote')
                .replace('{physical}', formatBytes(props.metrics()?.physical_total_bytes))
                .replace('{heap}', formatBytes(heapTotal(props.metrics())))
                .replace('{outside}', formatBytes(outside()))}
            </p>
          </Show>
        </InfoGrid>
      </Show>
    </div>
  );
};

export const MemorySection: Component<{
  internal: () => MemoryMetrics | null | undefined;
  psram: () => PsramMetrics | null | undefined;
}> = (props) => (
  <div class="grid gap-3">
    <InternalBlock metrics={props.internal} />
    <PsramBlock metrics={props.psram} />
  </div>
);
