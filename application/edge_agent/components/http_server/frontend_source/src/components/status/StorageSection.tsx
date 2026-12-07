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
  formatPercent,
  percentOf,
  placeholderValue,
} from '../../utils/format';
import {
  levelLabel,
  levelTone,
  mountedLabel,
  mountedTone,
  partitionWarning,
  percentLevel,
  usageTone,
  USAGE_WARNING_PERCENT,
} from '../../utils/status';
import { Callout, InfoCard, InfoGrid, ProgressBar, StatusText } from './primitives';

const tr = (key: TKey) => t(key) as string;

/** Short neutral placeholder for a value the firmware does not report. */
const unknownCell = () => (
  <span class="text-[var(--color-text-muted)]" title={tr('statusNoData')}>
    {placeholderValue()}
  </span>
);

function partitionPercent(partition: StoragePartition): number | null {
  return partition.used_percent ?? percentOf(partition.used_bytes, partition.size_bytes);
}

function partitionFree(partition: StoragePartition): number | null {
  if (partition.used_bytes == null || partition.size_bytes == null) return null;
  return Math.max(0, partition.size_bytes - partition.used_bytes);
}

function partitionLevel(partition: StoragePartition): StatusLevel | null {
  return partition.status ?? percentLevel(partitionPercent(partition));
}

function systemPartition(storage: StorageStatus | null | undefined): StoragePartition | null {
  if (!storage) return null;
  const usage = storage.system_partition;
  if (usage && usage.used_percent != null) {
    return {
      label: usage.label ?? 'system',
      size_bytes: usage.size_bytes ?? null,
      used_bytes: usage.used_bytes ?? null,
      used_percent: usage.used_percent,
      status: usage.status ?? null,
    };
  }
  const row = (storage.partitions ?? []).find((partition) => partition.label === 'system');
  return row ?? null;
}

const StorageTable: Component<{ partitions: StoragePartition[] }> = (props) => (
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
            const level = () => partitionLevel(partition);
            return (
              <tr class="border-t border-[var(--color-border-subtle)] align-middle">
                <th
                  scope="row"
                  class="sticky left-0 z-10 max-w-[9rem] break-words border-r border-[var(--color-border-subtle)] bg-[var(--color-surface)] px-2.5 py-1.5 font-mono text-[0.76rem] font-normal sm:max-w-none sm:whitespace-nowrap"
                >
                  {partition.label}
                </th>
                <td class="whitespace-nowrap px-2.5 py-1.5 text-right tabular-nums">
                  {formatBytes(partition.size_bytes)}
                </td>
                <td class="whitespace-nowrap px-2.5 py-1.5 text-right tabular-nums">
                  <Show when={partition.used_bytes !== null && partition.used_bytes !== undefined} fallback={unknownCell()}>
                    {formatBytes(partition.used_bytes)}
                  </Show>
                </td>
                <td class="whitespace-nowrap px-2.5 py-1.5 text-right tabular-nums">
                  <Show when={partitionFree(partition) !== null} fallback={unknownCell()}>
                    {formatBytes(partitionFree(partition))}
                  </Show>
                </td>
                <td class="px-2.5 py-1.5">
                  <Show when={percent() !== null} fallback={unknownCell()}>
                    <div class="flex min-w-[7rem] items-center gap-2">
                      <ProgressBar class="w-14" value={percent()} tone={usageTone(percent())} label={partition.label} />
                      <span class="whitespace-nowrap tabular-nums">{formatPercent(percent())}</span>
                    </div>
                  </Show>
                </td>
                <td class="px-2.5 py-1.5">
                  <Show when={level() !== null} fallback={unknownCell()}>
                    <StatusText label={levelLabel(level())} tone={levelTone(level())} />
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
  const system = () => systemPartition(props.storage());
  const systemPercent = () => {
    const partition = system();
    return partition ? partitionPercent(partition) : null;
  };
  const warning = () => {
    const percent = systemPercent();
    if (percent === null || percent < USAGE_WARNING_PERCENT) return null;
    const partition = system();
    if (!partition) return null;
    return {
      tone: percent >= 92 ? ('bad' as const) : ('warn' as const),
      message: partitionWarning(
        partition.label,
        formatPercent(percent),
        formatBytes(partitionFree(partition)),
      ),
    };
  };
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

      <Show when={warning()}>
        {(callout) => (
          <div class="mt-3">
            <Callout tone={callout().tone}>{callout().message}</Callout>
          </div>
        )}
      </Show>

      <h4 class="m-0 mt-3 text-[0.82rem] font-semibold text-[var(--color-text-primary)]">
        {tr('statusPartitions')}
      </h4>
      <Show
        when={partitions().length > 0}
        fallback={<p class="m-0 mt-1 text-[0.8rem] text-[var(--color-text-muted)]">{tr('statusPartitionsMissing')}</p>}
      >
        <StorageTable partitions={partitions()} />
      </Show>
    </>
  );
};
