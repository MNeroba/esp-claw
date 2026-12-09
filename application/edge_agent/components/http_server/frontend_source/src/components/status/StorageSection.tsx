/**
 * Storage section: filesystem facts plus ONE compact partition table.
 *
 * The table scrolls horizontally inside its own wrapper on narrow screens; the
 * page itself never scrolls sideways. Unknown usage is shown as a short neutral
 * placeholder instead of a fake zero.
 */
import { For, Show, type Component } from 'solid-js';
import { t, tf, type TKey } from '../../i18n';
import type { StatusLevel, StoragePartition, StorageStatus } from '../../api/client';
import {
  difference,
  formatBytes,
  formatCount,
  formatPercent,
  percentOf,
  placeholderValue,
} from '../../utils/format';
import {
  levelLabel,
  levelTone,
  mountedLabel,
  mountedTone,
  percentLevel,
  usageTone,
  type Tone,
} from '../../utils/status';
import { InfoCard, InfoGrid, ProgressBar, StatusText } from './primitives';

const tr = (key: TKey) => t(key) as string;

/** Short neutral placeholder for a value the firmware does not report. */
const unknownCell = () => (
  <span class="text-[var(--color-text-muted)]" title={tr('statusNoData')}>
    {placeholderValue()}
  </span>
);

/** Prefer entry counts for NVS and usable filesystem capacity for FATFS.
 * Older firmware can still provide only the physical-partition ratio. */
function partitionPercent(partition: StoragePartition): number | null {
  if (partition.nvs) {
    return partition.nvs.used_percent ??
      percentOf(partition.nvs.used_entries, partition.nvs.total_entries);
  }
  if (partition.volume_total_bytes != null && partition.volume_free_bytes != null) {
    return percentOf(
      difference(partition.volume_total_bytes, partition.volume_free_bytes),
      partition.volume_total_bytes,
    );
  }
  return partition.used_percent ?? percentOf(partition.used_bytes, partition.size_bytes);
}

function partitionFree(partition: StoragePartition): number | null {
  if (partition.nvs) return null;
  return partition.volume_free_bytes ?? partition.free_bytes ??
    difference(partition.size_bytes, partition.used_bytes);
}

function partitionLevel(partition: StoragePartition): StatusLevel | null {
  // Recalculate when the denominator differs from the legacy API ratio.
  return percentLevel(partitionPercent(partition)) ?? partition.status ?? null;
}

type PartitionRole =
  | 'read_only' | 'reserved' | 'active' | 'inactive_verified'
  | 'inactive_unverified' | 'inactive_unchecked' | 'unknown_app' | 'usage';

function partitionRole(partition: StoragePartition, activeLabel?: string | null): PartitionRole {
  if (partition.read_only === true || partition.label === 'system') return 'read_only';
  if (partition.reserved === true || partition.label === 'otadata' ||
      partition.label === 'phy_init') return 'reserved';
  if (partition.kind === 'app' || partition.type === 0 || /^ota_\d+$/.test(partition.label)) {
    const active = partition.active ?? (activeLabel ? partition.label === activeLabel : null);
    if (active === true) return 'active';
    if (active === null) return 'unknown_app';
    if (partition.image_verified === true) return 'inactive_verified';
    if (partition.image_verified === false) return 'inactive_unverified';
    return 'inactive_unchecked';
  }
  return 'usage';
}

function partitionState(partition: StoragePartition, role: PartitionRole): { label: string; tone: Tone } | null {
  switch (role) {
    case 'read_only': return { label: tr('statusPartitionReadOnly'), tone: 'neutral' };
    case 'reserved': return { label: tr('statusPartitionReserved'), tone: 'neutral' };
    case 'active': return { label: tr('statusPartitionActive'), tone: 'good' };
    case 'inactive_verified': return { label: tr('statusPartitionInactiveVerified'), tone: 'neutral' };
    case 'inactive_unverified': return { label: tr('statusPartitionInactiveUnverified'), tone: 'muted' };
    case 'inactive_unchecked': return { label: tr('statusPartitionInactiveUnchecked'), tone: 'muted' };
    case 'unknown_app': return null;
    default: {
      const level = partitionLevel(partition);
      return level === null ? null : { label: levelLabel(level), tone: levelTone(level) };
    }
  }
}

function partitionUsedText(partition: StoragePartition): string | null {
  if (partition.nvs) {
    const count = partition.nvs.used_entries;
    return count == null ? null : tf('statusNvsEntryCount', { count: formatCount(count) });
  }
  return partition.used_bytes == null ? null : formatBytes(partition.used_bytes);
}

function partitionFreeText(partition: StoragePartition): string | null {
  if (partition.nvs) {
    const count = partition.nvs.available_entries;
    return count == null ? null : tf('statusNvsEntryCount', { count: formatCount(count) });
  }
  const bytes = partitionFree(partition);
  return bytes == null ? null : formatBytes(bytes);
}

const StorageTable: Component<{ partitions: StoragePartition[]; activeLabel?: string | null }> = (props) => (
  <div
    class="mt-3 overflow-x-auto rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)]"
    role="region"
    tabindex="0"
    aria-label={tr('statusPartitions')}
  >
    <table class="w-full min-w-[40rem] border-collapse text-left text-[0.78rem]">
      <caption class="sr-only">{tr('statusPartitions')}</caption>
      <thead class="bg-[var(--color-surface-header)] text-[0.7rem] text-[var(--color-text-secondary)]">
        <tr>
          <th
            scope="col"
            class="sticky left-0 z-10 border-r border-[var(--color-border-subtle)] bg-[var(--color-surface-header)] px-2.5 py-1.5 font-medium"
          >
            {tr('statusPartitionLabel')}
          </th>
          <th scope="col" class="px-2.5 py-1.5 text-right font-medium">
            {tr('statusColCapacity')}
          </th>
          <th scope="col" class="px-2.5 py-1.5 text-right font-medium">
            {tr('statusColUsed')}
          </th>
          <th scope="col" class="px-2.5 py-1.5 text-right font-medium">
            {tr('statusColFree')}
          </th>
          <th scope="col" class="px-2.5 py-1.5 font-medium">
            {tr('statusColUsage')}
          </th>
          <th scope="col" class="px-2.5 py-1.5 font-medium">
            {tr('statusColStatus')}
          </th>
        </tr>
      </thead>
      <tbody>
        <For each={props.partitions}>
          {(partition) => {
            const percent = () => partitionPercent(partition);
            const role = () => partitionRole(partition, props.activeLabel);
            const state = () => partitionState(partition, role());
            return (
              <tr class="border-t border-[var(--color-border-subtle)] align-middle">
                <th
                  scope="row"
                  class="sticky left-0 z-10 max-w-[9rem] break-words border-r border-[var(--color-border-subtle)] bg-[var(--color-surface)] px-2.5 py-1.5 font-mono text-[0.76rem] font-normal sm:max-w-none sm:whitespace-nowrap"
                >
                  {partition.label}
                  <Show when={partition.image_version}>
                    <span class="block max-w-[16rem] break-all whitespace-normal text-[0.68rem] text-[var(--color-text-secondary)]">
                      {partition.image_version}
                    </span>
                  </Show>
                  <Show when={partition.volume_total_bytes != null}>
                    <span class="block whitespace-nowrap font-sans text-[0.68rem] text-[var(--color-text-secondary)]">
                      {tf('statusVolumeCapacity', { size: formatBytes(partition.volume_total_bytes) })}
                    </span>
                  </Show>
                  <Show when={partition.nvs?.total_entries != null}>
                    <span class="block whitespace-nowrap font-sans text-[0.68rem] text-[var(--color-text-secondary)]">
                      {tf('statusNvsCapacity', { count: formatCount(partition.nvs?.total_entries) })}
                    </span>
                  </Show>
                </th>
                <td class="whitespace-nowrap px-2.5 py-1.5 text-right tabular-nums">
                  {formatBytes(partition.size_bytes)}
                </td>
                <td class="whitespace-nowrap px-2.5 py-1.5 text-right tabular-nums">
                  <Show when={partitionUsedText(partition)} fallback={unknownCell()}>
                    {(value) => value()}
                  </Show>
                </td>
                <td class="whitespace-nowrap px-2.5 py-1.5 text-right tabular-nums">
                  <Show when={partitionFreeText(partition)} fallback={unknownCell()}>
                    {(value) => value()}
                  </Show>
                </td>
                <td class="px-2.5 py-1.5">
                  <Show when={percent() !== null} fallback={unknownCell()}>
                    <div class="flex min-w-[7rem] items-center gap-2">
                      <ProgressBar class="w-14" value={percent()} tone={role() === 'usage' ? usageTone(percent()) : 'neutral'} label={partition.label} />
                      <span class="whitespace-nowrap tabular-nums">{formatPercent(percent())}</span>
                    </div>
                  </Show>
                </td>
                <td class="px-2.5 py-1.5">
                  <Show when={state()} fallback={unknownCell()}>
                    {(value) => <StatusText label={value().label} tone={value().tone} />}
                  </Show>
                </td>
              </tr>
            );
          }}
        </For>
      </tbody>
    </table>
  </div>
);

export const StorageSection: Component<{ storage: () => StorageStatus | null | undefined }> = (props) => {
  const filesystem = () => props.storage()?.filesystem;
  const filesystemPercent = () =>
    filesystem()?.used_percent ?? percentOf(filesystem()?.used_bytes, filesystem()?.total_bytes);
  const partitions = () => props.storage()?.partitions ?? [];
  const ota = () => props.storage()?.ota;

  return (
    <>
      <InfoGrid>
        <InfoCard label={tr('statusFilesystem')} value={filesystem()?.type ?? tr('statusNoData')} nowrap />
        <InfoCard
          label={tr('statusMountPath')}
          value={filesystem()?.path ?? tr('statusNoData')}
          mono
          nowrap
        />
        <InfoCard
          label={tr('statusColStatus')}
          value={mountedLabel(filesystem()?.mounted)}
          tone={mountedTone(filesystem()?.mounted)}
        />
        <InfoCard label={tr('statusTotal')} value={formatBytes(filesystem()?.total_bytes)} />
        <InfoCard label={tr('statusUsed')} value={formatBytes(filesystem()?.used_bytes)} />
        <InfoCard label={tr('statusFree')} value={formatBytes(filesystem()?.free_bytes)} />
        <InfoCard
          label={tr('statusUsage')}
          value={formatPercent(filesystemPercent())}
          hint={
            filesystemPercent() === null ? undefined : (
              <ProgressBar
                class="mt-1 w-full"
                value={filesystemPercent()}
                tone={usageTone(filesystemPercent())}
                label={tr('statusUsage')}
              />
            )
          }
        />
        <InfoCard label={tr('statusMemoryFiles')} value={formatBytes(filesystem()?.agent_memory_files_bytes)} />
        <InfoCard label={tr('statusHistoryFiles')} value={formatBytes(filesystem()?.conversation_history_bytes)} />
        <InfoCard label={tr('statusFlash')} value={formatBytes(props.storage()?.flash_total_bytes)} />
        <InfoCard label={tr('statusFirmwareImage')} value={formatBytes(props.storage()?.firmware_image_bytes)} />
        <InfoCard
          label={tr('statusOtaPartition')}
          value={ota()?.label ?? props.storage()?.app_partition_label ?? tr('statusNoData')}
          mono
          nowrap
        />
        <InfoCard
          label={tr('statusOtaUsage')}
          value={formatPercent(ota()?.used_percent)}
          hint={
            ota()?.size_bytes != null
              ? tf('statusUsageHint', {
                  used: formatBytes(difference(ota()?.size_bytes, ota()?.free_bytes)),
                  total: formatBytes(ota()?.size_bytes),
                })
              : undefined
          }
        />
      </InfoGrid>

      <h4 class="m-0 mt-3 text-[0.82rem] font-semibold text-[var(--color-text-primary)]">
        {tr('statusPartitions')}
      </h4>
      <Show
        when={partitions().length > 0}
        fallback={<p class="m-0 mt-1 text-[0.8rem] text-[var(--color-text-muted)]">{tr('statusPartitionsMissing')}</p>}
      >
        <StorageTable
          partitions={partitions()}
          activeLabel={ota()?.label ?? props.storage()?.app_partition_label}
        />
        <p class="m-0 mt-2 text-[0.72rem] leading-relaxed text-[var(--color-text-secondary)]">
          {tr('statusPartitionUnitsHint')}
        </p>
      </Show>
    </>
  );
};
