/**
 * LLM diagnostics block shared by the System Status page.
 *
 * Shows the *real* provider identity next to the display label, the selected
 * model, backend type, configured/verified capabilities, the last request
 * result, latency, counters, token usage (including cached input when the
 * provider reports it), cost and the last safe error in a full-width block.
 */
import { Show, type Component, type JSX } from 'solid-js';
import { t, tf, type TKey } from '../../i18n';
import type { LlmStatus } from '../../api/client';
import {
  formatCost,
  formatCount,
  formatDateTime,
  formatDuration,
  formatText,
  unknownValue,
} from '../../utils/format';
import {
  configuredCapability,
  providerLabel,
  requestState,
  verifiedCapability,
  type Tone,
} from '../../utils/status';
import { Callout, Identifier, InfoCard, InfoGrid, StatList } from './primitives';

const tr = (key: TKey) => t(key) as string;

function tokens(llm: LlmStatus | null | undefined) {
  return llm?.tokens ?? null;
}

function counters(llm: LlmStatus | null | undefined): { label: string; value: string; tone?: Tone }[] {
  const failures = llm?.failure_count;
  const incomplete = llm?.incomplete_count;
  const timeouts = llm?.timeout_count;
  return [
    { label: tr('statusSuccessCount'), value: formatCount(llm?.success_count), tone: 'good' },
    { label: tr('statusFailureCount'), value: formatCount(failures), tone: failures ? 'bad' : 'neutral' },
    { label: tr('statusIncompleteCount'), value: formatCount(incomplete), tone: incomplete ? 'warn' : 'neutral' },
    { label: tr('statusCancelledCount'), value: formatCount(llm?.cancelled_count) },
    { label: tr('statusTimeoutCount'), value: formatCount(timeouts), tone: timeouts ? 'bad' : 'neutral' },
  ];
}

function tokenStats(llm: LlmStatus | null | undefined): { label: string; value: string }[] {
  const stats = tokens(llm);
  const items: { label: string; value: string }[] = [
    { label: tr('statusInputTokens'), value: formatCount(stats?.input_total) },
    { label: tr('statusOutputTokens'), value: formatCount(stats?.output_total) },
    { label: tr('statusReasoningTokens'), value: formatCount(stats?.reasoning_total) },
  ];
  if (stats?.cached_input_total !== null && stats?.cached_input_total !== undefined) {
    items.push({ label: tr('statusCachedInputTokens'), value: formatCount(stats.cached_input_total) });
  }
  items.push({ label: tr('statusTotalTokens'), value: formatCount(stats?.total) });
  return items;
}

function verifiedHint(llm: LlmStatus | null | undefined): JSX.Element | undefined {
  const at = llm?.capabilities?.verified_at_unix_seconds;
  const model = llm?.capabilities?.verified_model;
  // Only mention the model when it differs from the one in the model card.
  const differentModel = model && model !== llm?.model ? model : null;
  if (at == null && !differentModel) return undefined;
  return (
    <span class="flex flex-col gap-0.5">
      <Show when={at != null}>
        <span class="whitespace-nowrap">{formatDateTime(at)}</span>
      </Show>
      <Show when={differentModel}>
        <span class="block overflow-x-auto whitespace-nowrap font-mono text-[0.68rem]" title={differentModel ?? ''}>
          {differentModel}
        </span>
      </Show>
    </span>
  );
}

export const LlmDiagnostics: Component<{ llm: () => LlmStatus | null | undefined }> = (props) => {
  const configuredTools = () => props.llm()?.capabilities?.configured?.tools ?? props.llm()?.supports_tools;
  const configuredVision = () => props.llm()?.capabilities?.configured?.vision ?? props.llm()?.supports_vision;
  const verifiedTools = () => props.llm()?.capabilities?.verified?.tools;
  const verifiedVision = () => props.llm()?.capabilities?.verified?.vision;
  const lastRequest = () => props.llm()?.last_request ?? null;
  const request = () => requestState(lastRequest()?.status ?? props.llm()?.last_request_status);
  const duration = () => lastRequest()?.duration_ms ?? props.llm()?.last_duration_ms;
  const cost = () => props.llm()?.cost ?? null;
  const errorText = () => (props.llm()?.last_error ?? '').trim();

  return (
    <InfoGrid>
      <InfoCard
        label={tr('statusProvider')}
        value={providerLabel(props.llm()?.provider_identity, props.llm()?.provider)}
        hint={props.llm()?.provider_identity ?? undefined}
        hintTone="muted"
      />
      <InfoCard
        label={tr('statusModel')}
        value={<Identifier value={formatText(props.llm()?.model)} />}
        span={2}
      />
      <InfoCard label={tr('statusBackend')} value={formatText(props.llm()?.backend_type)} mono nowrap />
      <InfoCard
        label={tr('statusTools')}
        value={configuredCapability(configuredTools()).label}
        tone={configuredCapability(configuredTools()).tone}
      />
      <InfoCard
        label={tr('statusVerifiedTools')}
        value={verifiedCapability(configuredTools(), verifiedTools()).label}
        tone={verifiedCapability(configuredTools(), verifiedTools()).tone}
        hint={verifiedTools() ? verifiedHint(props.llm()) : undefined}
      />
      <InfoCard
        label={tr('statusVision')}
        value={configuredCapability(configuredVision()).label}
        tone={configuredCapability(configuredVision()).tone}
      />
      <InfoCard
        label={tr('statusVerifiedVision')}
        value={verifiedCapability(configuredVision(), verifiedVision()).label}
        tone={verifiedCapability(configuredVision(), verifiedVision()).tone}
        hint={verifiedVision() ? verifiedHint(props.llm()) : undefined}
      />
      <InfoCard
        label={tr('statusRequestStatus')}
        value={request().label}
        tone={request().tone}
        hint={
          lastRequest()?.finish_reason
            ? tf('statusFinishReasonValue', { value: lastRequest()!.finish_reason ?? '' })
            : undefined
        }
      />
      <InfoCard label={tr('statusDuration')} value={formatDuration(duration())} nowrap />
      <InfoCard label={tr('statusAverageDuration')} value={formatDuration(props.llm()?.average_duration_ms)} />
      <InfoCard label={tr('statusLastSuccess')} value={formatDateTime(props.llm()?.last_success_unix_seconds)} />
      <InfoCard
        label={tr('statusRequestCounters')}
        value={<StatList items={counters(props.llm())} />}
        span={2}
      />
      <InfoCard
        label={tr('statusTokens')}
        value={<StatList items={tokenStats(props.llm())} />}
        span={2}
      />
      <InfoCard
        label={tr('statusCost')}
        value={cost()?.available === false ? unknownValue() : formatCost(cost()?.total_usd)}
        hint={
          cost()?.available === false
            ? undefined
            : `${tr('statusCostLast')}: ${formatCost(cost()?.last_usd)}`
        }
      />
      <Show when={errorText()}>
        <Callout tone="bad">{errorText()}</Callout>
      </Show>
    </InfoGrid>
  );
};
