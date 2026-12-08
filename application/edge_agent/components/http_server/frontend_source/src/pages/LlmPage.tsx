import { createEffect, createSignal, For, Show, type Component } from 'solid-js';
import { t } from '../i18n';
import { type AppConfig, type LlmTestConfig } from '../api/client';
import {
  fetchOpenCodeGoModels,
  fetchOpenRouterModels,
  type LlmModelOption,
} from '../api/llmModels';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { CollapsibleConfigBlock, StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { SelectInput, TextInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Banner } from '../components/ui/Banner';
import { Switch } from '../components/ui/Switch';
import { Button } from '../components/ui/Button';
import { LabelLink } from '../components/ui/LabelLink';
import { getProviderLinks } from '../constants/externalLinks';
import { formatDateTimeMs } from '../utils/automations';
import { pushToast } from '../state/toast';
import { LlmTestPanel } from '../components/llm/LlmTestPanel';
import { LlmDiagnostics } from '../components/status/LlmDiagnostics';
import { appConfig, appStatus } from '../state/config';

type PresetKey = 'opencode_go' | 'openrouter' | 'openai_compatible';

type ProviderPreset = {
  llm_backend_type: string;
  llm_endpoint_provider: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort?: string;
  llm_default_image_max_bytes: string;
  llm_supports_tools: boolean;
  llm_supports_vision: boolean;
  llm_image_remote_url_only: boolean;
  llm_model: string;
  advanced: boolean;
};

const PROVIDER_PRESETS: Record<PresetKey, ProviderPreset> = {
  opencode_go: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://opencode.ai/inference/go/openai/v1',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_tokens',
    llm_reasoning_effort: 'max',
    llm_default_image_max_bytes: '524288',
    llm_supports_tools: true,
    llm_supports_vision: false,
    llm_image_remote_url_only: false,
    llm_model: 'deepseek-v4.1-flash',
    advanced: false,
  },
  openrouter: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://openrouter.ai/api/v1',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_tools: true,
    llm_supports_vision: false,
    llm_image_remote_url_only: false,
    llm_model: 'deepseek/deepseek-v4.1-flash',
    advanced: false,
  },
  openai_compatible: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.openai.com/v1',
    llm_auth_type: 'bearer',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_default_image_max_bytes: '524288',
    llm_supports_tools: true,
    llm_supports_vision: true,
    llm_image_remote_url_only: false,
    llm_model: 'gpt-5.4',
    advanced: true,
  },
};

const PRESET_BUTTONS: PresetKey[] = [
  'opencode_go',
  'openrouter',
  'openai_compatible',
];

type LlmForm = {
  llm_api_key: string;
  llm_model: string;
  llm_timeout_ms: string;
  llm_max_tokens: string;
  llm_backend_type: string;
  llm_endpoint_provider: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort: string;
  llm_supports_tools: boolean;
  llm_supports_vision: boolean;
  llm_image_remote_url_only: boolean;
  image_quality: string;
  image_auto_optimize: boolean;
};

function isPositiveInteger(value: string): boolean {
  return /^[1-9]\d*$/.test(value);
}

function parseBool(value: string | undefined): boolean {
  return value === 'true' || value === '1';
}

function presetLabel(key: PresetKey): string {
  switch (key) {
    case 'opencode_go':
      return t('llmProviderOpenCodeGo') as string;
    case 'openrouter':
      return t('llmProviderOpenRouter') as string;
    case 'openai_compatible':
      return t('llmProviderOpenaiCompatible') as string;
  }
}

export const LlmPage: Component = () => {
  const tab = createConfigTab<LlmForm>({
    tab: 'llm',
    groups: ['llm'],
    toForm: (config: Partial<AppConfig>) => ({
      llm_api_key: config.llm_api_key ?? '',
      llm_model: config.llm_model ?? '',
      llm_timeout_ms: config.llm_timeout_ms ?? '',
      llm_max_tokens: config.llm_max_tokens ?? '',
      llm_backend_type: config.llm_backend_type ?? '',
      llm_endpoint_provider: config.llm_endpoint_provider || 'static',
      llm_base_url: config.llm_base_url ?? '',
      llm_auth_type: config.llm_auth_type ?? '',
      llm_default_image_max_bytes: config.llm_default_image_max_bytes ?? '',
      llm_max_tokens_field: config.llm_max_tokens_field ?? '',
      llm_reasoning_effort: config.llm_reasoning_effort ?? 'medium',
      llm_supports_tools: parseBool(config.llm_supports_tools),
      llm_supports_vision: parseBool(config.llm_supports_vision),
      llm_image_remote_url_only: parseBool(config.llm_image_remote_url_only),
      image_quality: config.image_quality || 'balanced',
      image_auto_optimize: config.image_auto_optimize === undefined || parseBool(config.image_auto_optimize),
    }),
    fromForm: (form) => ({
      llm_api_key: form.llm_api_key.trim(),
      llm_model: form.llm_model.trim(),
      llm_timeout_ms: form.llm_timeout_ms.trim(),
      llm_max_tokens: form.llm_max_tokens.trim(),
      llm_backend_type: form.llm_backend_type.trim(),
      llm_endpoint_provider: form.llm_endpoint_provider.trim(),
      llm_base_url: form.llm_base_url.trim(),
      llm_auth_type: form.llm_auth_type.trim(),
      llm_default_image_max_bytes: form.llm_default_image_max_bytes.trim(),
      llm_max_tokens_field: form.llm_max_tokens_field.trim(),
      llm_reasoning_effort: form.llm_reasoning_effort.trim(),
      llm_supports_tools: String(form.llm_supports_tools),
      llm_supports_vision: String(form.llm_supports_vision),
      llm_image_remote_url_only: String(form.llm_image_remote_url_only),
    }),
  });
  const [validationError, setValidationError] = createSignal<string | null>(null);
  const [advancedOpen, setAdvancedOpen] = createSignal(false);
  const [selectedPreset, setSelectedPreset] = createSignal<PresetKey | null>(null);
  const [providerCustom, setProviderCustom] = createSignal(false);
  const [modelCatalog, setModelCatalog] = createSignal<LlmModelOption[]>([]);
  const [modelCatalogLoading, setModelCatalogLoading] = createSignal(false);
  const [modelCatalogLoadedFor, setModelCatalogLoadedFor] = createSignal<PresetKey | null>(null);
  const [modelCatalogError, setModelCatalogError] = createSignal<string | null>(null);

  const isOpenAICompatible = () =>
    tab.form.llm_base_url.trim().toLowerCase().startsWith('https://api.openai.com/');
  const detectedPreset = (): PresetKey | null =>
    isOpenCodeGo() ? 'opencode_go'
      : isOpenRouter() ? 'openrouter'
        : isOpenAICompatible() ? 'openai_compatible'
          : null;
  const currentPreset = () => (providerCustom() ? null : (selectedPreset() ?? detectedPreset()));
  // Plain accessor: this runs before the provider helper consts below would be
  // initialized if it were an eager createMemo during component setup.
  const providerLinks = () => {
    const key = currentPreset();
    return key ? getProviderLinks(key) : undefined;
  };

  const isOpenCodeGo = () =>
    tab.form.llm_base_url.trim().toLowerCase().startsWith('https://opencode.ai/inference/go/');
  const isOpenRouter = () =>
    tab.form.llm_base_url.trim().toLowerCase().startsWith('https://openrouter.ai/api/v1');
  const modelCatalogProvider = (): PresetKey | null =>
    isOpenCodeGo() ? 'opencode_go' : isOpenRouter() ? 'openrouter' : null;
  const modelCatalogHint = () => modelCatalogProvider() === 'openrouter'
    ? (t('llmModelsOpenRouterHint') as string)
    : (t('llmModelsSourceHint') as string);
  const openRouterApiKey = () => {
    const key = tab.form.llm_api_key.trim();
    return key && !key.includes('*') ? key : undefined;
  };

  let modelCatalogRequestId = 0;
  const loadModelCatalog = async () => {
    const providerKey = modelCatalogProvider();
    if (!providerKey) return;
    const requestId = ++modelCatalogRequestId;
    if (modelCatalogLoadedFor() !== providerKey) setModelCatalog([]);
    setModelCatalogLoading(true);
    setModelCatalogError(null);
    try {
      const models = providerKey === 'openrouter'
        ? await fetchOpenRouterModels(openRouterApiKey())
        : await fetchOpenCodeGoModels();
      if (requestId === modelCatalogRequestId && modelCatalogProvider() === providerKey) {
        setModelCatalog(models);
        setModelCatalogLoadedFor(providerKey);
      }
    } catch (error) {
      if (requestId === modelCatalogRequestId && modelCatalogProvider() === providerKey) {
        setModelCatalogError(error instanceof Error ? error.message : String(error));
        setModelCatalogLoadedFor(providerKey);
      }
    } finally {
      if (requestId === modelCatalogRequestId) setModelCatalogLoading(false);
    }
  };

  createEffect(() => {
    const providerKey = modelCatalogProvider();
    if (!tab.loading() && providerKey && modelCatalogLoadedFor() !== providerKey) {
      void loadModelCatalog();
    }
  });

  const selectedModel = () => modelCatalog().find((model) => model.id === tab.form.llm_model);
  const reasoningEfforts = () => selectedModel()?.reasoningEfforts ?? [];
  const timeoutSeconds = () => {
    const ms = Number(tab.form.llm_timeout_ms);
    return Number.isFinite(ms) && ms > 0 ? String(Math.round(ms / 1000)) : '';
  };
  const setTimeoutSeconds = (value: string) => {
    if (!value.trim()) {
      tab.setForm('llm_timeout_ms', '');
      return;
    }
    const seconds = Number(value);
    if (!Number.isFinite(seconds) || seconds < 0) return;
    tab.setForm('llm_timeout_ms', String(Math.round(seconds * 1000)));
  };

  const applyModelCapabilities = (model: LlmModelOption) => {
    tab.setForm('llm_model', model.id);
    if (model.supportsTools !== undefined) tab.setForm('llm_supports_tools', model.supportsTools);
    if (model.supportsVision !== undefined) tab.setForm('llm_supports_vision', model.supportsVision);
    if (model.reasoningEfforts !== undefined) {
      const currentEffort = tab.form.llm_reasoning_effort;
      tab.setForm('llm_reasoning_effort', model.reasoningEfforts.includes(currentEffort)
        ? currentEffort
        : model.reasoningEfforts[0] ?? '');
    } else if (model.supportsReasoning !== undefined) {
      tab.setForm('llm_reasoning_effort', '');
    }
  };

  /** Config snapshot sent with every diagnostic run. */
  const testConfig = (): LlmTestConfig => ({
    llm_api_key: tab.form.llm_api_key,
    llm_backend_type: tab.form.llm_backend_type,
    llm_endpoint_provider: tab.form.llm_endpoint_provider,
    llm_model: tab.form.llm_model,
    llm_base_url: tab.form.llm_base_url,
    llm_auth_type: tab.form.llm_auth_type,
    llm_timeout_ms: tab.form.llm_timeout_ms,
    llm_max_tokens: tab.form.llm_max_tokens,
    llm_default_image_max_bytes: tab.form.llm_default_image_max_bytes,
    llm_max_tokens_field: tab.form.llm_max_tokens_field,
    llm_reasoning_effort: tab.form.llm_reasoning_effort,
    llm_supports_tools: String(tab.form.llm_supports_tools),
    llm_supports_vision: String(tab.form.llm_supports_vision),
    llm_image_remote_url_only: String(tab.form.llm_image_remote_url_only),
  });

  createEffect(() => {
    void tab.form.llm_api_key;
    void tab.form.llm_model;
    void tab.form.llm_max_tokens;
    void tab.form.llm_backend_type;
    void tab.form.llm_endpoint_provider;
    void tab.form.llm_base_url;
    void tab.form.llm_auth_type;
    void tab.form.llm_default_image_max_bytes;
    void tab.form.llm_max_tokens_field;
    void tab.form.llm_reasoning_effort;
    void tab.form.llm_supports_tools;
    void tab.form.llm_supports_vision;
    void tab.form.llm_image_remote_url_only;
    setValidationError(null);
  });

  const applyPreset = (key: PresetKey) => {
    const preset = PROVIDER_PRESETS[key];
    tab.setForm('llm_backend_type', preset.llm_backend_type);
    tab.setForm('llm_endpoint_provider', preset.llm_endpoint_provider);
    tab.setForm('llm_base_url', preset.llm_base_url);
    tab.setForm('llm_auth_type', preset.llm_auth_type);
    tab.setForm('llm_max_tokens_field', preset.llm_max_tokens_field);
    tab.setForm('llm_reasoning_effort', preset.llm_reasoning_effort ?? 'medium');
    tab.setForm('llm_default_image_max_bytes', preset.llm_default_image_max_bytes);
    tab.setForm('llm_supports_tools', preset.llm_supports_tools);
    tab.setForm('llm_supports_vision', preset.llm_supports_vision);
    tab.setForm('llm_image_remote_url_only', preset.llm_image_remote_url_only);
    tab.setForm('llm_model', preset.llm_model);
    setSelectedPreset(key);
    setProviderCustom(false);
    setAdvancedOpen(preset.advanced);
    setModelCatalogLoadedFor(null);
    setModelCatalogError(null);
  };

  const globalAgentBusy = () => {
    const agent = appStatus()?.agent;
    const state = agent?.state ?? '';
    const activeState =
      !!state && state !== 'Idle' && state !== 'Error' && state !== 'Unavailable';
    return activeState || (agent?.queue_size ?? 0) > 0;
  };

  const activeModel = () => appStatus()?.llm?.model || '';
  const savedModel = () => appConfig().llm_model || '';
  const restartPending = () => !!activeModel() && !!savedModel() && activeModel() !== savedModel();
  const configuredTools = () => tab.form.llm_supports_tools;
  const configuredVision = () => tab.form.llm_supports_vision;
  const verifiedTools = () => appStatus()?.llm?.capabilities?.verified?.tools;
  const verifiedVision = () => appStatus()?.llm?.capabilities?.verified?.vision;
  const hasVerifiedCapabilities = () =>
    verifiedTools() !== null && verifiedTools() !== undefined ||
    verifiedVision() !== null && verifiedVision() !== undefined;
  const verifiedAt = () => appStatus()?.llm?.capabilities?.verified_at_unix_seconds;

  const handleSave = async () => {
    if (globalAgentBusy()) {
      pushToast(t('chatModelBusy') as string, 'error', 5000);
      return;
    }
    const requiredFields: Array<[keyof LlmForm, string]> = [
      ['llm_model', t('llmModel') as string],
      ['llm_max_tokens', t('llmMaxTokens') as string],
      ['llm_backend_type', t('llmBackend') as string],
      ['llm_default_image_max_bytes', t('llmDefaultImageMaxBytes') as string],
      ['llm_max_tokens_field', t('llmMaxTokensField') as string],
      ['llm_reasoning_effort', t('llmReasoningEffort') as string],
    ];
    if (!tab.form.llm_endpoint_provider || tab.form.llm_endpoint_provider === 'static') {
      requiredFields.push(['llm_base_url', t('llmBaseUrl') as string]);
      if (tab.form.llm_auth_type !== 'none') {
        requiredFields.push(['llm_api_key', t('llmApiKey') as string]);
      }
    }
    const missing = requiredFields
      .filter(([key]) => typeof tab.form[key] === 'string' && !(tab.form[key] as string).trim())
      .map(([, label]) => label);

    if (missing.length > 0) {
      const message = (t('llmValidationRequiredFields') as string).replace(
        '{fields}',
        missing.join(' / '),
      );
      setValidationError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    if (!isPositiveInteger(tab.form.llm_max_tokens.trim())) {
      const message = t('llmValidationMaxTokens') as string;
      setValidationError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    if (!isPositiveInteger(tab.form.llm_default_image_max_bytes.trim())) {
      const message = t('llmValidationImageMaxBytes') as string;
      setValidationError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    await tab.save();
  };

  return (
    <TabShell>
      <PageHeader title={t('navLlm') as string} description={t('sectionLlm') as string} />
      <Show when={tab.loading()}>
        <div class="px-5 pt-4">
          <Banner kind="info" message={t('statusLoading') as string} />
        </div>
      </Show>
      <Show when={validationError() ?? tab.error()}>
        <div class="px-5 pt-4">
          <Banner kind="error" message={validationError() ?? tab.error() ?? undefined} />
        </div>
      </Show>
      {/* Wait for the loaded baseline before accepting edits. */}
      <fieldset class="min-w-0 border-0 p-0 m-0 mt-2 divide-y divide-[var(--color-border-subtle)]" disabled={tab.loading()} aria-busy={tab.loading()}>
        <StaticConfigBlock title={t('sectionLlm') as string}>
          <div class="flex flex-col gap-3 pt-2">
            <div class="flex flex-wrap items-center gap-x-4 gap-y-1 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-white/[0.02] px-3 py-2 text-[0.72rem]">
              <span class="text-[var(--color-text-muted)]">
                {t('llmActiveConfig') as string}{' '}
                <code class="font-mono text-[var(--color-text-secondary)]">{activeModel() || '—'}</code>
              </span>
              <span class="text-[var(--color-text-muted)]">
                {t('llmSavedConfig') as string}{' '}
                <code class="font-mono text-[var(--color-text-secondary)]">{savedModel() || '—'}</code>
              </span>
              <Show when={tab.dirty()}>
                <span class="text-[var(--color-orange)]">● {t('unsavedIndicator')}</span>
              </Show>
              <Show when={restartPending()}>
                <span class="text-[var(--color-orange)]">{t('llmRestartPending') as string}</span>
              </Show>
            </div>
            <div class="flex flex-col gap-2">
              <div class="text-[0.8rem] text-[var(--color-text-secondary)] font-medium">
                {t('llmProvider') as string}
              </div>
              <select
                class="w-full max-w-md rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] px-3 py-2 text-sm text-[var(--color-text-primary)] outline-none focus:border-[var(--color-border-accent)]"
                value={currentPreset() ?? 'custom'}
                onChange={(event) => {
                  const key = event.currentTarget.value as PresetKey | 'custom';
                  if (key === 'custom') {
                    setProviderCustom(true);
                    setSelectedPreset(null);
                    setAdvancedOpen(true);
                    return;
                  }
                  applyPreset(key);
                }}
              >
                <option value="custom">{t('llmProviderCustom') as string}</option>
                <For each={PRESET_BUTTONS}>
                  {(key) => <option value={key}>{presetLabel(key)}</option>}
                </For>
              </select>
              <p class="m-0 text-[0.72rem] text-[var(--color-text-muted)]">
                {t('llmProviderHint') as string}
              </p>
            </div>
            <div class="grid gap-3 sm:grid-cols-2">
              <TextInput
                type="password"
                label={
                  <>
                    {t('llmApiKey')}
                    <Show when={providerLinks()}>
                      {(links) => (
                        <LabelLink href={links().consoleUrl}>
                          {t('llmProviderConsole') as string} ↗
                        </LabelLink>
                      )}
                    </Show>
                  </>
                }
                value={tab.form.llm_api_key}
                onInput={(event) => tab.setForm('llm_api_key', event.currentTarget.value)}
              />
              <TextInput
                label={
                  <>
                    {t('llmModel')}
                    <Show when={providerLinks()}>
                      {(links) => (
                        <LabelLink href={links().docsUrl}>
                          {t('llmProviderDocs') as string} ↗
                        </LabelLink>
                      )}
                    </Show>
                  </>
                }
                hint={modelCatalogHint()}
                value={tab.form.llm_model}
                list="llm-model-options"
                onInput={(event) => tab.setForm('llm_model', event.currentTarget.value)}
                onChange={(event) => {
                  const model = modelCatalog().find((item) => item.id === event.currentTarget.value);
                  if (model) applyModelCapabilities(model);
                }}
              />
              <datalist id="llm-model-options">
                <For each={modelCatalog()}>
                  {(model) => <option value={model.id}>{model.name} ({model.id})</option>}
                </For>
              </datalist>
              <Show when={modelCatalogProvider()}>
                <div class="sm:col-span-2 flex flex-wrap items-center gap-3">
                  <Button
                    size="sm"
                    variant="secondary"
                    disabled={modelCatalogLoading()}
                    onClick={() => void loadModelCatalog()}
                  >
                    {modelCatalogLoading()
                      ? (t('llmModelsLoading') as string)
                      : (t('llmModelsRefresh') as string)}
                  </Button>
                  <span class="text-xs text-[var(--color-text-muted)]">
                    {t('llmModelsManualHint') as string}
                  </span>
                  <Show when={modelCatalogError()}>
                    <span class="text-xs text-red-400" role="alert">{modelCatalogError()}</span>
                  </Show>
                </div>
              </Show>
              <TextInput
                label={t('llmMaxOutputTokens')}
                hint={t('llmMaxOutputTokensHint') as string}
                placeholder={t('llmMaxTokensPlaceholder') as string}
                value={tab.form.llm_max_tokens}
                onInput={(event) => tab.setForm('llm_max_tokens', event.currentTarget.value)}
              />
              <label class="flex flex-col gap-1.5 text-[0.8rem] text-[var(--color-text-secondary)]">
                {t('llmReasoningEffort') as string}
                <select
                  class="w-full rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] px-3 py-2 text-sm text-[var(--color-text-primary)] outline-none focus:border-[var(--color-border-accent)]"
                  value={tab.form.llm_reasoning_effort}
                  onChange={(event) => tab.setForm('llm_reasoning_effort', event.currentTarget.value)}
                >
                  <option value="">{t('llmReasoningEffortAuto') as string}</option>
                  <For each={reasoningEfforts()}>{(effort) => <option value={effort}>{effort}</option>}</For>
                  <Show when={reasoningEfforts().length === 0}>
                    <option value="low">low</option>
                    <option value="medium">medium</option>
                    <option value="high">high</option>
                  </Show>
                </select>
              </label>
              <TextInput
                type="number"
                min="1"
                step="1"
                label={t('llmTimeoutSeconds')}
                hint={t('llmTimeoutSecondsHint') as string}
                placeholder={t('llmTimeoutSecondsPlaceholder') as string}
                value={timeoutSeconds()}
                onInput={(event) => setTimeoutSeconds(event.currentTarget.value)}
              />
            </div>
            <div class="flex flex-wrap items-center gap-x-4 gap-y-1 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] px-3 py-2 text-[0.72rem] text-[var(--color-text-muted)]">
              <span class="font-medium text-[var(--color-text-secondary)]">{t('llmCapabilitiesConfigured') as string}</span>
              <span>{t('llmCapabilityTools') as string}: <b class={configuredTools() ? 'text-[var(--color-green)]' : ''}>{configuredTools() ? (t('llmCapabilityYes') as string) : (t('llmCapabilityNo') as string)}</b></span>
              <span>{t('llmCapabilityVision') as string}: <b class={configuredVision() ? 'text-[var(--color-green)]' : ''}>{configuredVision() ? (t('llmCapabilityYes') as string) : (t('llmCapabilityNo') as string)}</b></span>
              <span class="h-3 w-px bg-[var(--color-border-subtle)]" />
              <span class="font-medium text-[var(--color-text-secondary)]">{t('llmCapabilitiesVerified') as string}</span>
              <Show
                when={hasVerifiedCapabilities()}
                fallback={<span>{t('llmCapabilityNotVerified') as string}</span>}
              >
                <span>{t('llmCapabilityTools') as string}: <b class={verifiedTools() ? 'text-[var(--color-green)]' : ''}>{verifiedTools() ? (t('llmCapabilityYes') as string) : (t('llmCapabilityNo') as string)}</b></span>
                <span>{t('llmCapabilityVision') as string}: <b class={verifiedVision() ? 'text-[var(--color-green)]' : ''}>{verifiedVision() ? (t('llmCapabilityYes') as string) : (t('llmCapabilityNo') as string)}</b></span>
                <Show when={verifiedAt()}>
                  <span>{formatDateTimeMs((verifiedAt() ?? 0) * 1000, false)}</span>
                </Show>
              </Show>
            </div>
            <LlmTestPanel
              config={testConfig}
              modelReady={() => tab.form.llm_model.trim().length > 0}
              toolsEnabled={() => tab.form.llm_supports_tools}
              visionEnabled={() => tab.form.llm_supports_vision}
            />
            <details class="rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] p-3">
              <summary class="cursor-pointer text-sm font-semibold text-[var(--color-text-primary)]">
                {t('llmDeviceStatus') as string}
              </summary>
              <p class="mb-2 mt-1 text-[0.72rem] text-[var(--color-text-secondary)]">
                {t('llmDeviceStatusHint') as string}
              </p>
              <Show
                when={appStatus()?.llm}
                fallback={<p class="m-0 text-[0.8rem] text-[var(--color-text-secondary)]">{t('llmDeviceStatusEmpty') as string}</p>}
              >
                <LlmDiagnostics llm={() => appStatus()?.llm} />
              </Show>
            </details>
          </div>
        </StaticConfigBlock>
        <CollapsibleConfigBlock
          title={t('llmAdvanced') as string}
          defaultOpen={false}
          open={advancedOpen()}
          onOpenChange={setAdvancedOpen}
        >
          <div class="grid gap-3 sm:grid-cols-2 pt-2">
            <TextInput
              label={t('llmEndpointProvider')}
              value={tab.form.llm_endpoint_provider}
              onInput={(event) => tab.setForm('llm_endpoint_provider', event.currentTarget.value)}
            />
            <TextInput
              label={t('llmBackend')}
              placeholder={t('llmBackendPlaceholder') as string}
              value={tab.form.llm_backend_type}
              onInput={(event) => tab.setForm('llm_backend_type', event.currentTarget.value)}
            />
            <TextInput
              type="url"
              label={t('llmBaseUrl')}
              placeholder={t('llmBaseUrlPlaceholder') as string}
              value={tab.form.llm_base_url}
              onInput={(event) => tab.setForm('llm_base_url', event.currentTarget.value)}
            />
            <TextInput
              label={t('llmAuthType')}
              placeholder={t('llmAuthTypePlaceholder') as string}
              value={tab.form.llm_auth_type}
              onInput={(event) => tab.setForm('llm_auth_type', event.currentTarget.value)}
            />
            <TextInput
              label={t('llmMaxTokensField')}
              placeholder={t('llmMaxTokensFieldPlaceholder') as string}
              value={tab.form.llm_max_tokens_field}
              onInput={(event) => tab.setForm('llm_max_tokens_field', event.currentTarget.value)}
            />
            <TextInput
              label={t('llmDefaultImageMaxBytes')}
              placeholder={t('llmDefaultImageMaxBytesPlaceholder') as string}
              value={tab.form.llm_default_image_max_bytes}
              onInput={(event) =>
                tab.setForm('llm_default_image_max_bytes', event.currentTarget.value)
              }
            />
            <SelectInput
              label={t('imageQuality') as string}
              value={tab.form.image_quality}
              onChange={(event) => tab.setForm('image_quality', event.currentTarget.value)}
            >
              <option value="fast">{t('imageQualityFast') as string}</option>
              <option value="balanced">{t('imageQualityBalanced') as string}</option>
              <option value="high">{t('imageQualityHigh') as string}</option>
            </SelectInput>
            <div class="flex items-start">
              <Switch
                checked={tab.form.image_auto_optimize}
                onChange={(checked) => tab.setForm('image_auto_optimize', checked)}
                label={t('imageAutoOptimize') as string}
                hint={t('imageAutoOptimizeHint') as string}
              />
            </div>
            <div class="flex items-start">
              <Switch
                checked={tab.form.llm_supports_tools}
                onChange={(checked) => tab.setForm('llm_supports_tools', checked)}
                label={t('llmSupportsTools') as string}
              />
            </div>
            <div class="flex items-start">
              <Switch
                checked={tab.form.llm_supports_vision}
                onChange={(checked) => tab.setForm('llm_supports_vision', checked)}
                label={t('llmSupportsVision') as string}
              />
            </div>
            <div class="flex items-start">
              <Switch
                checked={tab.form.llm_image_remote_url_only}
                onChange={(checked) => tab.setForm('llm_image_remote_url_only', checked)}
                label={t('llmImageRemoteUrlOnly') as string}
              />
            </div>
          </div>
        </CollapsibleConfigBlock>
      </fieldset>
      <SavePanel
        dirty={tab.dirty()}
        saving={tab.saving()}
        onSave={() => handleSave().catch(() => undefined)}
        onDiscard={tab.discard}
        disabled={globalAgentBusy()}
        note={globalAgentBusy() ? (t('chatModelBusy') as string) : (t('restartHint') as string)}
      />
    </TabShell>
  );
};
