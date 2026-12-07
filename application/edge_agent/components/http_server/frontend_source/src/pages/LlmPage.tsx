import { createEffect, createMemo, createSignal, For, Show, type Component } from 'solid-js';
import { t } from '../i18n';
import {
  fetchLlmTest,
  startLlmTest,
  type AppConfig,
  type LlmTestConfig,
  type LlmTestKind,
  type LlmTestResult,
} from '../api/client';
import {
  fetchOpenCodeGoModels,
  fetchOpenRouterModels,
  type LlmModelOption,
} from '../api/llmModels';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { CollapsibleConfigBlock, StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { TextInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Banner } from '../components/ui/Banner';
import { Switch } from '../components/ui/Switch';
import { Button } from '../components/ui/Button';
import { LabelLink } from '../components/ui/LabelLink';
import { getProviderLinks } from '../constants/externalLinks';
import { pushToast } from '../state/toast';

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
  const [modelCatalog, setModelCatalog] = createSignal<LlmModelOption[]>([]);
  const [modelCatalogLoading, setModelCatalogLoading] = createSignal(false);
  const [modelCatalogLoadedFor, setModelCatalogLoadedFor] = createSignal<PresetKey | null>(null);
  const [modelCatalogError, setModelCatalogError] = createSignal<string | null>(null);
  const [modelSearchQuery, setModelSearchQuery] = createSignal('');
  const [testing, setTesting] = createSignal<LlmTestKind | null>(null);
  const [testResult, setTestResult] = createSignal<LlmTestResult | null>(null);
  const [testError, setTestError] = createSignal<string | null>(null);
  const providerLinks = createMemo(() => {
    const key = selectedPreset();
    return key ? getProviderLinks(key) : undefined;
  });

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

  const visibleModels = () => {
    const providerKey = modelCatalogProvider();
    if (!providerKey || modelCatalogLoadedFor() !== providerKey) return [];
    const query = modelSearchQuery().trim().toLocaleLowerCase();
    return modelCatalog().filter((model) =>
      !query || model.name.toLocaleLowerCase().includes(query) || model.id.toLocaleLowerCase().includes(query),
    );
  };

  const selectedModel = () => modelCatalog().find((model) => model.id === tab.form.llm_model);
  const reasoningEfforts = () => selectedModel()?.reasoningEfforts ?? [];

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

  let autoCapabilitiesKey = '';
  createEffect(() => {
    const providerKey = modelCatalogProvider();
    const modelId = tab.form.llm_model;
    if (!providerKey || modelCatalogLoadedFor() !== providerKey || modelCatalog().length === 0) return;
    const model = selectedModel();
    const key = `${providerKey}:${modelId}`;
    if (key === autoCapabilitiesKey) return;
    autoCapabilitiesKey = key;
    if (model) {
      applyModelCapabilities(model);
    } else {
      tab.setForm('llm_supports_tools', false);
      tab.setForm('llm_supports_vision', false);
      tab.setForm('llm_reasoning_effort', '');
    }
  });

  const runLlmTest = async (check: LlmTestKind) => {
    setTesting(check);
    setTestResult(null);
    setTestError(null);
    const config: LlmTestConfig = {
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
    };
    try {
      const { job_id } = await startLlmTest(check, config);
      let result = await fetchLlmTest(job_id);
      while (!result.done) {
        await new Promise((resolve) => window.setTimeout(resolve, 900));
        result = await fetchLlmTest(job_id);
      }
      setTestResult(result);
      if (result.ok) pushToast(result.message, 'success');
      else setTestError(result.message);
    } catch (error) {
      setTestError(error instanceof Error ? error.message : String(error));
    } finally {
      setTesting(null);
    }
  };

  const formatBytes = (value?: number) => value === undefined || value === 0
    ? (t('sysInfoNone') as string)
    : `${(value / 1024).toFixed(value < 10240 ? 1 : 0)} KB`;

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
    setAdvancedOpen(preset.advanced);
    setModelCatalogLoadedFor(null);
    setModelCatalogError(null);
    setModelSearchQuery('');
  };

  const handleSave = async () => {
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
            <div class="flex flex-col gap-2">
              <div class="text-[0.8rem] text-[var(--color-text-secondary)] font-medium">
                {t('llmFillDefaults') as string}
              </div>
              <div class="flex flex-wrap gap-2">
                {PRESET_BUTTONS.map((key) => (
                  <Button
                    size="sm"
                    variant="secondary"
                    active={selectedPreset() === key}
                    onClick={() => applyPreset(key)}
                  >
                    {presetLabel(key)}
                  </Button>
                ))}
              </div>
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
                value={tab.form.llm_model}
                onInput={(event) => tab.setForm('llm_model', event.currentTarget.value)}
              />
              <Show when={modelCatalogProvider()}>
                <div class="sm:col-span-2 flex flex-col gap-2">
                  <div class="flex flex-wrap items-center gap-3">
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
                      {modelCatalogHint()}
                    </span>
                  </div>
                  <Show when={modelCatalogError()}>
                    <p class="m-0 text-xs text-red-400" role="alert">{modelCatalogError()}</p>
                  </Show>
                  <Show when={modelCatalog().length > 0 && modelCatalogLoadedFor() === modelCatalogProvider()}>
                    <label class="flex flex-col gap-1.5 text-[0.8rem] text-[var(--color-text-secondary)]">
                      {t('llmModelsSearch') as string}
                      <input
                        type="search"
                        class="w-full rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] px-3 py-2 text-sm text-[var(--color-text-primary)] outline-none focus:border-[var(--color-border-accent)]"
                        placeholder={t('llmModelsSearchPlaceholder') as string}
                        value={modelSearchQuery()}
                        onInput={(event) => setModelSearchQuery(event.currentTarget.value)}
                      />
                    </label>
                    <label class="flex flex-col gap-1.5 text-[0.8rem] text-[var(--color-text-secondary)]">
                      {t('llmModelsFromApi') as string}
                      <select
                        class="w-full rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] px-3 py-2 text-sm text-[var(--color-text-primary)] outline-none focus:border-[var(--color-border-accent)]"
                        value={visibleModels().some((model) => model.id === tab.form.llm_model)
                          ? tab.form.llm_model
                          : ''}
                        onChange={(event) => {
                          const model = visibleModels().find((item) => item.id === event.currentTarget.value);
                          if (!model) return;
                          applyModelCapabilities(model);
                          setModelSearchQuery('');
                        }}
                      >
                        <option value="">{t('llmModelsChoose') as string}</option>
                        <For each={visibleModels()}>
                          {(model) => <option value={model.id}>{model.name} ({model.id})</option>}
                        </For>
                      </select>
                    </label>
                    <Show when={visibleModels().length === 0}>
                      <p class="m-0 text-xs text-[var(--color-text-muted)]">{t('llmModelsNoMatches') as string}</p>
                    </Show>
                  </Show>
                </div>
              </Show>
              <TextInput
                label={t('llmMaxTokens')}
                placeholder={t('llmMaxTokensPlaceholder') as string}
                value={tab.form.llm_max_tokens}
                onInput={(event) => tab.setForm('llm_max_tokens', event.currentTarget.value)}
              />
            </div>
            <section class="flex flex-col gap-2 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] p-3">
              <h3 class="m-0 text-sm font-semibold text-[var(--color-text-primary)]">
                {t('llmTestTitle') as string}
              </h3>
              <div class="flex flex-wrap gap-2">
                <Button
                  size="sm"
                  variant="secondary"
                  disabled={testing() !== null || !tab.form.llm_model.trim()}
                  onClick={() => void runLlmTest('connection')}
                >
                  {testing() === 'connection' ? (t('llmTestRunning') as string) : (t('llmTestConnection') as string)}
                </Button>
                <Button
                  size="sm"
                  variant="secondary"
                  disabled={testing() !== null || !tab.form.llm_model.trim() || !tab.form.llm_supports_tools}
                  onClick={() => void runLlmTest('tools')}
                >
                  {testing() === 'tools' ? (t('llmTestRunning') as string) : (t('llmTestTools') as string)}
                </Button>
                <Button
                  size="sm"
                  variant="secondary"
                  disabled={testing() !== null || !tab.form.llm_model.trim() || !tab.form.llm_supports_vision}
                  onClick={() => void runLlmTest('vision')}
                >
                  {testing() === 'vision' ? (t('llmTestRunning') as string) : (t('llmTestVision') as string)}
                </Button>
              </div>
              <Show when={testing()}>
                <p class="m-0 text-xs text-[var(--color-text-muted)]" role="status">{t('llmTestRunning') as string}</p>
              </Show>
              <Show when={testError()}>
                <p class="m-0 text-sm text-red-400" role="alert">{testError()}</p>
              </Show>
              <Show when={testResult()?.done ? testResult() : undefined}>
                {(result) => (
                  <>
                    <p class={`m-0 text-sm ${result().ok ? 'text-emerald-400' : 'text-red-400'}`} role="status">
                      {result().message}
                    </p>
                    <div class="grid gap-2 sm:grid-cols-2 lg:grid-cols-3 text-xs text-[var(--color-text-secondary)]">
                      <Show when={result().duration_ms !== undefined}>
                        <div>{t('llmTestDuration') as string}: {result().duration_ms} ms</div>
                      </Show>
                      <Show when={result().total_tokens !== undefined}>
                        <div>{t('llmTestTokens') as string}: {result().total_tokens}</div>
                      </Show>
                      <Show when={result().prompt_tokens !== undefined}>
                        <div>{t('llmTestInputTokens') as string}: {result().prompt_tokens}</div>
                      </Show>
                      <Show when={result().completion_tokens !== undefined}>
                        <div>{t('llmTestOutputTokens') as string}: {result().completion_tokens}</div>
                      </Show>
                      <Show when={result().reasoning_tokens !== undefined}>
                        <div>{t('llmTestReasoningTokens') as string}: {result().reasoning_tokens}</div>
                      </Show>
                      <Show when={result().cost_usd !== undefined}>
                        <div>{t('llmTestCost') as string}: ${result().cost_usd?.toFixed(6)}</div>
                      </Show>
                      <Show when={result().psram_free_after_bytes !== undefined}>
                        <div>{t('llmTestPsramFree') as string}: {formatBytes(result().psram_free_after_bytes)}</div>
                      </Show>
                      <Show when={result().psram_largest_free_block_bytes !== undefined}>
                        <div>{t('llmTestPsramBlock') as string}: {formatBytes(result().psram_largest_free_block_bytes)}</div>
                      </Show>
                    </div>
                  </>
                )}
              </Show>
            </section>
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
            <label class="flex flex-col gap-1.5 text-[0.8rem] text-[var(--color-text-secondary)]">
              {t('llmReasoningEffort') as string}
              <select
                class="w-full rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] px-3 py-2 text-sm text-[var(--color-text-primary)] outline-none focus:border-[var(--color-border-accent)]"
                value={tab.form.llm_reasoning_effort}
                onChange={(event) => tab.setForm('llm_reasoning_effort', event.currentTarget.value)}
              >
                <option value="">{t('llmReasoningEffortAuto') as string}</option>
                <For each={reasoningEfforts()}>{(effort) => <option value={effort}>{effort}</option>}</For>
              </select>
            </label>
            <TextInput
              label={t('llmTimeout')}
              placeholder={t('llmTimeoutPlaceholder') as string}
              value={tab.form.llm_timeout_ms}
              onInput={(event) => tab.setForm('llm_timeout_ms', event.currentTarget.value)}
            />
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
        note={t('restartHint') as string}
      />
    </TabShell>
  );
};
