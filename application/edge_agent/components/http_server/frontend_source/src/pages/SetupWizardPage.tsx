import {
  For,
  Show,
  batch,
  createEffect,
  createMemo,
  createSignal,
  Match,
  onMount,
  Switch,
  type Component,
} from 'solid-js';
import { createStore } from 'solid-js/store';
import type { AppConfig } from '../api/client';
import {
  fetchOpenCodeGoModels,
  fetchOpenRouterModels,
  type LlmModelOption,
} from '../api/llmModels';
import { diffConfigPatch } from '../api/client';
import { LanguageSwitcher } from '../components/layout/LanguageSwitcher';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { TextInput } from '../components/ui/FormField';
import { LabelLink } from '../components/ui/LabelLink';
import { getProviderLinks } from '../constants/externalLinks';
import { SearchFields, type SearchConfig } from '../components/system/SearchFields';
import { t } from '../i18n';
import { appConfig, ensureConfigGroups, saveConfig, configGeneration } from '../state/config';
import { pushToast } from '../state/toast';
import { mutationErrorText } from '../utils/mutation';

type TabId =
  | 'status'
  | 'basic'
  | 'llm'
  | 'im'
  | 'webreq'
  | 'memory'
  | 'webim'
  | 'capabilities'
  | 'skills'
  | 'files';

type SetupWizardPageProps = {
  onRestartRequest: (targetTab: TabId) => void;
};

type ProviderKey = 'opencode_go' | 'openrouter' | 'openai_compatible';
type PlatformId = 'telegram';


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
  llm_supports_tools: string;
  llm_supports_vision: string;
  llm_image_remote_url_only: string;
};

type ImForm = {
  tg_bot_token: string;
  tg_admin_user_id: string;
};


type SearchForm = SearchConfig & {
  search_http_allowlist: string;
};

type ProviderPreset = {
  llm_backend_type: string;
  llm_endpoint_provider: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort?: string;
  llm_supports_tools: string;
  llm_supports_vision: string;
  llm_image_remote_url_only: string;
  llm_model: string;
};

const PROVIDER_PRESETS: Record<ProviderKey, ProviderPreset> = {
  opencode_go: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://opencode.ai/inference/go/openai/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_reasoning_effort: 'max',
    llm_supports_tools: 'true',
    llm_supports_vision: 'false',
    llm_image_remote_url_only: 'false',
    llm_model: 'deepseek-v4.1-flash',
  },
  openrouter: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://openrouter.ai/api/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'false',
    llm_image_remote_url_only: 'false',
    llm_model: 'deepseek/deepseek-v4.1-flash',
  },
  openai_compatible: {
    llm_backend_type: 'openai_compatible',
    llm_endpoint_provider: 'static',
    llm_base_url: 'https://api.openai.com/v1',
    llm_auth_type: 'bearer',
    llm_default_image_max_bytes: '524288',
    llm_max_tokens_field: 'max_completion_tokens',
    llm_supports_tools: 'true',
    llm_supports_vision: 'true',
    llm_image_remote_url_only: 'false',
    llm_model: 'gpt-5.4',
  },
};

const PRESET_BUTTONS: ProviderKey[] = ['opencode_go', 'openrouter', 'openai_compatible'];
const PLATFORM_ORDER: PlatformId[] = ['telegram'];

function llmFromConfig(config: Partial<AppConfig>): LlmForm {
  return {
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
    llm_supports_tools: config.llm_supports_tools ?? 'false',
    llm_supports_vision: config.llm_supports_vision ?? 'false',
    llm_image_remote_url_only: config.llm_image_remote_url_only ?? 'false',
  };
}

function imFromConfig(config: Partial<AppConfig>): ImForm {
  return {
    tg_bot_token: config.tg_bot_token ?? '',
    tg_admin_user_id: config.tg_admin_user_id ?? '',
  };
}

function searchFromConfig(config: Partial<AppConfig>): SearchForm {
  return {
    search_provider: config.search_provider ?? 'tavily',
    search_brave_key: config.search_brave_key ?? '',
    search_tavily_key: config.search_tavily_key ?? '',
    search_http_allowlist: config.search_http_allowlist ?? '',
  };
}

function llmToPatch(form: LlmForm): Partial<AppConfig> {
  return {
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
    llm_supports_tools: form.llm_supports_tools,
    llm_supports_vision: form.llm_supports_vision,
    llm_image_remote_url_only: form.llm_image_remote_url_only,
  };
}

function imToPatch(form: ImForm): Partial<AppConfig> {
  return {
    tg_bot_token: form.tg_bot_token.trim(),
    tg_admin_user_id: form.tg_admin_user_id.trim(),
  };
}

function searchToPatch(form: SearchForm): Partial<AppConfig> {
  return {
    search_provider: form.search_provider,
    search_brave_key: form.search_brave_key.trim(),
    search_tavily_key: form.search_tavily_key.trim(),
    search_http_allowlist: form.search_http_allowlist.trim(),
  };
}

function isAdvancedProvider(key: ProviderKey): boolean {
  return key === 'openai_compatible';
}

function providerLabel(key: ProviderKey): string {
  switch (key) {
    case 'opencode_go':
      return t('llmProviderOpenCodeGo') as string;
    case 'openrouter':
      return t('llmProviderOpenRouter') as string;
    case 'openai_compatible':
      return t('llmProviderOpenaiCompatible') as string;
  }
}

function selectedPlatformsFromForm(form: ImForm): PlatformId[] {
  return form.tg_bot_token.trim() || form.tg_admin_user_id.trim() ? ['telegram'] : [];
}

function platformLabel(_id: PlatformId): string {
  return t('imTelegramTitle') as string;
}

function isTelegramToken(value: string): boolean {
  return /^\d+:[A-Za-z0-9_-]{20,}$/.test(value);
}


export const SetupWizardPage: Component<SetupWizardPageProps> = (props) => {
  const [step, setStep] = createSignal(0);
  const [loading, setLoading] = createSignal(true);
  const [saving, setSaving] = createSignal(false);
  const [error, setError] = createSignal<string | null>(null);
  const [llmForm, setLlmForm] = createStore<LlmForm>(llmFromConfig({}));
  const [imForm, setImForm] = createStore<ImForm>(imFromConfig({}));
  const [searchForm, setSearchForm] = createStore<SearchForm>(searchFromConfig({}));
  const [provider, setProvider] = createSignal<ProviderKey>('opencode_go');
  const [modelCatalog, setModelCatalog] = createSignal<LlmModelOption[]>([]);
  const [modelCatalogLoading, setModelCatalogLoading] = createSignal(false);
  const [modelCatalogLoadedFor, setModelCatalogLoadedFor] = createSignal<ProviderKey | null>(null);
  const [modelCatalogError, setModelCatalogError] = createSignal<string | null>(null);
  const [modelSearchQuery, setModelSearchQuery] = createSignal('');
  const [selectedPlatforms, setSelectedPlatforms] = createSignal<PlatformId[]>([]);

  let llmBaseline: Partial<AppConfig> = {};
  let imBaseline: Partial<AppConfig> = {};
  let searchBaseline: Partial<AppConfig> = {};

  onMount(async () => {
    setLoading(true);
    setError(null);

    {
      const offsetMin = new Date().getTimezoneOffset();
      const absH = Math.floor(Math.abs(offsetMin) / 60);
      const absM = Math.abs(offsetMin) % 60;
      const sign = offsetMin >= 0 ? '' : '-';
      const tz = `UTC${sign}${absH}${absM ? ':' + String(absM).padStart(2, '0') : ''}`;
      saveConfig({ time_timezone: tz }).catch(() => {
        console.error('Failed to save time_timezone to config');
      });
    }

    try {
      await ensureConfigGroups(['llm', 'im', 'search']);
      batch(() => {
        const config = appConfig();
        const nextLlm = llmFromConfig(config);
        const nextIm = imFromConfig(config);
        const baseUrl = nextLlm.llm_base_url.trim().toLowerCase();
        setProvider(
          baseUrl.startsWith('https://opencode.ai/inference/go/')
            ? 'opencode_go'
            : baseUrl.startsWith('https://openrouter.ai/api/v1')
              ? 'openrouter'
              : 'openai_compatible',
        );
        const hasAnyLlmConfig = [
          nextLlm.llm_api_key,
          nextLlm.llm_model,
          nextLlm.llm_backend_type,
          nextLlm.llm_base_url,
        ].some((value) => value.trim().length > 0);
        setLlmForm(nextLlm);
        setImForm(nextIm);
        const nextSearch = searchFromConfig(config);
        setSearchForm(nextSearch);
        llmBaseline = llmToPatch(nextLlm);
        imBaseline = imToPatch(nextIm);
        searchBaseline = searchToPatch(nextSearch);
        setSelectedPlatforms(selectedPlatformsFromForm(nextIm));
        if (!hasAnyLlmConfig) {
          applyPreset('opencode_go');
        }
      });
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setLoading(false);
    }
  });

  const steps = createMemo(() => [
    { title: t('setupStepLlm') as string, description: t('setupStepLlmDesc') as string },
    { title: t('setupStepIm') as string, description: t('setupStepImDesc') as string },
    { title: t('setupStepSearch') as string, description: t('setupStepSearchDesc') as string },
    { title: t('setupStepDone') as string, description: t('setupStepDoneDesc') as string },
  ]);

  const remainingPlatforms = createMemo(() =>
    PLATFORM_ORDER.filter((id) => !selectedPlatforms().includes(id)),
  );
  const providerLinks = createMemo(() => getProviderLinks(provider()));
  const isOpenCodeGo = () =>
    llmForm.llm_base_url.trim().toLowerCase().startsWith('https://opencode.ai/inference/go/');
  const isOpenRouter = () =>
    llmForm.llm_base_url.trim().toLowerCase().startsWith('https://openrouter.ai/api/v1');
  const modelCatalogProvider = (): ProviderKey | null =>
    isOpenCodeGo() ? 'opencode_go' : isOpenRouter() ? 'openrouter' : null;
  const modelCatalogHint = () => modelCatalogProvider() === 'openrouter'
    ? (t('llmModelsOpenRouterHint') as string)
    : (t('llmModelsSourceHint') as string);
  const openRouterApiKey = () => {
    const key = llmForm.llm_api_key.trim();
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
    if (providerKey && modelCatalogLoadedFor() !== providerKey) {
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

  const selectedModel = () => modelCatalog().find((model) => model.id === llmForm.llm_model);
  const reasoningEfforts = () => selectedModel()?.reasoningEfforts ?? [];

  const applyModelCapabilities = (model: LlmModelOption) => {
    setLlmForm('llm_model', model.id);
    if (model.supportsTools !== undefined) {
      setLlmForm('llm_supports_tools', String(model.supportsTools));
    }
    if (model.supportsVision !== undefined) {
      setLlmForm('llm_supports_vision', String(model.supportsVision));
    }
    if (model.reasoningEfforts !== undefined) {
      const currentEffort = llmForm.llm_reasoning_effort;
      setLlmForm('llm_reasoning_effort', model.reasoningEfforts.includes(currentEffort)
        ? currentEffort
        : model.reasoningEfforts[0] ?? '');
    } else if (model.supportsReasoning !== undefined) {
      setLlmForm('llm_reasoning_effort', '');
    }
  };

  let autoCapabilitiesKey = '';
  createEffect(() => {
    const providerKey = modelCatalogProvider();
    const modelId = llmForm.llm_model;
    if (!providerKey || modelCatalogLoadedFor() !== providerKey || modelCatalog().length === 0) return;
    const model = selectedModel();
    const key = `${providerKey}:${modelId}`;
    if (key === autoCapabilitiesKey) return;
    autoCapabilitiesKey = key;
    if (model) {
      applyModelCapabilities(model);
    } else {
      setLlmForm('llm_supports_tools', 'false');
      setLlmForm('llm_supports_vision', 'false');
      setLlmForm('llm_reasoning_effort', '');
    }
  });

  const applyPreset = (key: ProviderKey) => {
    const preset = PROVIDER_PRESETS[key];
    setProvider(key);
    setLlmForm('llm_backend_type', preset.llm_backend_type);
    setLlmForm('llm_endpoint_provider', preset.llm_endpoint_provider);
    setLlmForm('llm_base_url', preset.llm_base_url);
    setLlmForm('llm_auth_type', preset.llm_auth_type);
    setLlmForm('llm_default_image_max_bytes', preset.llm_default_image_max_bytes);
    setLlmForm('llm_max_tokens_field', preset.llm_max_tokens_field);
    setLlmForm('llm_reasoning_effort', preset.llm_reasoning_effort ?? 'medium');
    setLlmForm('llm_supports_tools', preset.llm_supports_tools);
    setLlmForm('llm_supports_vision', preset.llm_supports_vision);
    setLlmForm('llm_image_remote_url_only', preset.llm_image_remote_url_only);
    setLlmForm('llm_model', preset.llm_model);
    setModelCatalogLoadedFor(null);
    setModelCatalogError(null);
    setModelSearchQuery('');
  };

  const next = () => setStep((value) => Math.min(value + 1, steps().length - 1));
  const prev = () => setStep((value) => Math.max(value - 1, 0));

  const savePatch = async (
    full: Partial<AppConfig>,
    baseline: Partial<AppConfig>,
    onSaved: () => void,
  ) => {
    const version = configGeneration();
    const patch = diffConfigPatch(full, baseline);
    if (Object.keys(patch).length === 0) {
      onSaved();
      next();
      return;
    }
    setSaving(true);
    setError(null);
    try {
      await saveConfig(patch);
      if (version !== configGeneration()) return;
      onSaved();
      pushToast(t('setupSavedStep') as string, 'success');
      next();
    } catch (err) {
      const message = mutationErrorText(err, t('saveError') as string);
      setError(message);
      pushToast(message, 'error', 5000);
    } finally {
      setSaving(false);
    }
  };

  const saveLlm = async () => {
    const requiredFields: Array<[string, string]> = [
      [llmForm.llm_model, t('llmModel') as string],
    ];
    if (!llmForm.llm_endpoint_provider || llmForm.llm_endpoint_provider === 'static') {
      requiredFields.push([llmForm.llm_base_url, t('llmBaseUrl') as string]);
      if (llmForm.llm_auth_type !== 'none') {
        requiredFields.push([llmForm.llm_api_key, t('llmApiKey') as string]);
      }
    }

    if (isAdvancedProvider(provider())) {
      requiredFields.push([llmForm.llm_backend_type, t('llmBackend') as string]);
      requiredFields.push([llmForm.llm_max_tokens_field, t('llmMaxTokensField') as string]);
    }

    const missing = requiredFields.filter(([value]) => !value.trim()).map(([, label]) => label);

    if (missing.length > 0) {
      const message = (t('llmValidationRequiredFields') as string).replace(
        '{fields}',
        missing.join(' / '),
      );
      setError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    const full = llmToPatch(llmForm);
    await savePatch(full, llmBaseline, () => {
      llmBaseline = full;
    });
  };


  const saveIm = async () => {
    const token = imForm.tg_bot_token.trim();
    const adminId = imForm.tg_admin_user_id.trim();
    const message = token && !adminId
      ? (t('tgAdminUserIdRequired') as string)
      : adminId && !token
        ? (t('tgBotTokenRequired') as string)
        : adminId && !/^[1-9]\d{0,19}$/.test(adminId)
          ? (t('tgAdminUserIdInvalid') as string)
          : token && token !== imBaseline.tg_bot_token && !isTelegramToken(token)
            ? (t('imValidationInvalidField') as string)
                .replace('{platform}', t('imTelegramTitle') as string)
                .replace('{field}', t('tgBotToken') as string)
            : null;

    if (message) {
      setError(message);
      pushToast(message, 'error', 5000);
      return;
    }

    const full = imToPatch(imForm);
    await savePatch(full, imBaseline, () => {
      imBaseline = full;
    });
  };

  const saveSearch = async () => {
    const full = searchToPatch(searchForm);
    await savePatch(full, searchBaseline, () => {
      searchBaseline = full;
    });
  };

  const addPlatform = (id: PlatformId) => {
    setSelectedPlatforms((prev) => (prev.includes(id) ? prev : [...prev, id]));
  };

  const clearPlatform = (id: PlatformId) => {
    setSelectedPlatforms((prev) => prev.filter((item) => item !== id));
    setImForm('tg_bot_token', '');
    setImForm('tg_admin_user_id', '');
  };

  const renderPlatformCard = (id: PlatformId) => (
    <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] overflow-hidden">
      <div class="flex items-center justify-between gap-3 px-5 py-3.5 border-b border-[var(--color-border-subtle)] bg-white/[0.015]">
        <h3 class="m-0 text-[0.9rem] font-semibold text-[var(--color-text-primary)]">{platformLabel(id)}</h3>
        <Button variant="danger-ghost" size="sm" onClick={() => clearPlatform(id)}>
          {t('setupImRemove')}
        </Button>
      </div>
      <div class="p-5">
        <div class="grid gap-4 sm:grid-cols-2">
          <TextInput
            type="password"
            label={t('tgBotToken')}
            value={imForm.tg_bot_token}
            onInput={(event) => setImForm('tg_bot_token', event.currentTarget.value)}
          />
          <TextInput
            type="text"
            label={t('tgAdminUserId')}
            placeholder="123456789"
            value={imForm.tg_admin_user_id}
            onInput={(event) => setImForm('tg_admin_user_id', event.currentTarget.value)}
          />
        </div>
        <p class="mt-3 text-xs leading-relaxed text-[var(--color-text-muted)]">{t('tgAdminUserIdHint')}</p>
      </div>
    </div>
  );

  return (
    <div class="min-h-screen bg-[radial-gradient(circle_at_top,rgba(232,54,45,0.12),transparent_36%),linear-gradient(180deg,#16161b_0%,#0e1014_100%)]">
      <div class="max-w-4xl mx-auto px-4 py-8 sm:px-6 sm:py-10">
        <div class="rounded-[var(--radius-lg)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] overflow-hidden shadow-[0_24px_80px_rgba(0,0,0,0.28)]">
          <div class="px-6 py-6 border-b border-[var(--color-border-subtle)]">
            <div class="flex items-start justify-between gap-4">
              <div>
                <p class="m-0 text-[0.78rem] uppercase tracking-[0.18em] text-[var(--color-accent-soft)]">
                  {t('setupEyebrow')}
                </p>
                <h1 class="m-0 mt-2 text-2xl font-semibold text-[var(--color-text-primary)]">
                  {t('setupTitle')}
                </h1>
                <p class="m-0 mt-2 text-[0.92rem] text-[var(--color-text-muted)] max-w-2xl">
                  {t('setupIntro')}
                </p>
              </div>
              <div class="shrink-0">
                <LanguageSwitcher />
              </div>
            </div>
            <div class="grid gap-2 sm:grid-cols-4 mt-5">
              <For each={steps()}>
                {(item, index) => (
                  <div
                    class={[
                      'rounded-[var(--radius-sm)] border px-3 py-3',
                      index() === step()
                        ? 'border-[var(--color-border-accent)] bg-[var(--color-accent)]/10'
                        : index() < step()
                          ? 'border-[rgba(104,211,145,0.22)] bg-[rgba(104,211,145,0.08)]'
                          : 'border-[var(--color-border-subtle)] bg-white/[0.02]',
                    ].join(' ')}
                  >
                    <div class="text-[0.74rem] text-[var(--color-text-muted)]">
                      {(t('setupStepLabel') as string).replace('{index}', String(index() + 1))}
                    </div>
                    <div class="mt-1 text-[0.88rem] font-medium text-[var(--color-text-primary)]">
                      {item.title}
                    </div>
                  </div>
                )}
              </For>
            </div>
          </div>

          <div class="p-6 sm:p-8">
            <Show when={loading()}>
              <Banner kind="info" message={t('statusLoading') as string} />
            </Show>
            <Show when={!loading() && error()}>
              <div class="mb-4">
                <Banner kind="error" message={error() ?? undefined} />
              </div>
            </Show>
            <Show when={!loading()}>
              <div class="mb-6">
                <h2 class="m-0 text-xl font-semibold text-[var(--color-text-primary)]">
                  {steps()[step()]?.title}
                </h2>
                <p class="m-0 mt-2 text-[0.9rem] text-[var(--color-text-muted)]">
                  {steps()[step()]?.description}
                </p>
              </div>

              <Switch>
                <Match when={step() === 0}>
                  <div class="grid gap-4 sm:grid-cols-2">
                    <div class="sm:col-span-2 flex flex-col gap-2">
                      <div class="text-[0.8rem] text-[var(--color-text-secondary)] font-medium">
                        {t('llmFillDefaults') as string}
                      </div>
                      <div class="flex flex-wrap gap-2">
                        <For each={PRESET_BUTTONS}>
                          {(key) => (
                            <Button
                              size="sm"
                              variant="secondary"
                              active={provider() === key}
                              onClick={() => applyPreset(key)}
                            >
                              {providerLabel(key)}
                            </Button>
                          )}
                        </For>
                      </div>
                    </div>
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
                      value={llmForm.llm_model}
                      onInput={(event) => setLlmForm('llm_model', event.currentTarget.value)}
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
                              value={visibleModels().some((model) => model.id === llmForm.llm_model)
                                ? llmForm.llm_model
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
                      value={llmForm.llm_api_key}
                      onInput={(event) => setLlmForm('llm_api_key', event.currentTarget.value)}
                    />

                    <label class="flex flex-col gap-1.5 text-[0.8rem] text-[var(--color-text-secondary)]">
                      {t('llmReasoningEffort') as string}
                      <select
                        class="w-full rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-[var(--color-bg-input)] px-3 py-2 text-sm text-[var(--color-text-primary)] outline-none focus:border-[var(--color-border-accent)]"
                        value={llmForm.llm_reasoning_effort}
                        onChange={(event) => setLlmForm('llm_reasoning_effort', event.currentTarget.value)}
                      >
                        <option value="">{t('llmReasoningEffortAuto') as string}</option>
                        <For each={reasoningEfforts()}>{(effort) => <option value={effort}>{effort}</option>}</For>
                      </select>
                    </label>

                    <Show when={isAdvancedProvider(provider())}>
                      <>
                        <TextInput
                          label={t('llmBackend')}
                          placeholder={t('llmBackendPlaceholder') as string}
                          value={llmForm.llm_backend_type}
                          onInput={(event) =>
                            setLlmForm('llm_backend_type', event.currentTarget.value)
                          }
                        />
                        <TextInput
                          type="url"
                          label={t('llmBaseUrl')}
                          placeholder={t('llmBaseUrlPlaceholder') as string}
                          value={llmForm.llm_base_url}
                          onInput={(event) => setLlmForm('llm_base_url', event.currentTarget.value)}
                        />
                        <TextInput
                          label={t('llmMaxTokensField')}
                          placeholder={t('llmMaxTokensFieldPlaceholder') as string}
                          value={llmForm.llm_max_tokens_field}
                          onInput={(event) =>
                            setLlmForm('llm_max_tokens_field', event.currentTarget.value)
                          }
                        />
                      </>
                    </Show>
                  </div>
                </Match>

                <Match when={step() === 1}>
                  <div class="flex flex-col gap-5">
                    {/* Platform picker — always visible */}
                    <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] px-4 py-3">
                      <div class="flex flex-wrap items-center gap-3 min-h-[2rem]">
                        <p class="m-0 text-[0.82rem] text-[var(--color-text-muted)] flex-1 min-w-[12rem]">
                          {t('setupImPickerHint')}
                        </p>
                        <Show
                          when={remainingPlatforms().length > 0}
                          fallback={
                            <span class="text-[0.8rem] text-[var(--color-text-muted)] italic">
                              {t('setupImAdded')}
                            </span>
                          }
                        >
                          <div class="flex flex-wrap gap-2">
                            <For each={remainingPlatforms()}>
                              {(id) => (
                                <Button
                                  size="sm"
                                  variant="secondary"
                                  onClick={() => addPlatform(id)}
                                >
                                  + {platformLabel(id)}
                                </Button>
                              )}
                            </For>
                          </div>
                        </Show>
                      </div>
                    </div>

                    {/* Empty state */}
                    <Show when={selectedPlatforms().length === 0}>
                      <div class="rounded-[var(--radius-lg)] border border-dashed border-[var(--color-border-subtle)] bg-white/[0.02] px-6 py-10 flex flex-col items-center justify-center text-center">
                        <p class="m-0 text-[var(--color-text-primary)] font-medium">
                          {t('setupImEmpty')}
                        </p>
                        <p class="m-0 mt-2 text-[0.86rem] text-[var(--color-text-muted)]">
                          {t('setupImPickerHint')}
                        </p>
                      </div>
                    </Show>

                    {/* Platform cards */}
                    <For each={selectedPlatforms()}>{(id) => renderPlatformCard(id)}</For>
                  </div>
                </Match>

                <Match when={step() === 2}>
                  <div class="grid gap-4 sm:grid-cols-2">
                    <SearchFields
                      form={searchForm}
                      onChange={(field, value) => setSearchForm(field, value)}
                    />
                    <TextInput
                      label={t('webreqHttpAllowlist')}
                      placeholder={t('webreqHttpAllowlistPlaceholder') as string}
                      value={searchForm.search_http_allowlist}
                      onInput={(event) =>
                        setSearchForm('search_http_allowlist', event.currentTarget.value)
                      }
                    />
                  </div>
                </Match>

                <Match when={step() === 3}>
                  <div class="space-y-4">
                    <Banner kind="success" message={t('setupRestartBanner') as string} />
                  </div>
                </Match>
              </Switch>
            </Show>
          </div>

          <div class="px-6 py-5 border-t border-[var(--color-border-subtle)] flex flex-wrap items-center justify-between gap-3">
            <div>
              <Show when={step() > 0 && step() < 3}>
                <Button variant="ghost" onClick={prev} disabled={saving()}>
                  {t('setupBack')}
                </Button>
              </Show>
            </div>
            <div class="flex flex-wrap items-center justify-end gap-2">
              <Show when={step() < 3}>
                <span class="text-[0.82rem] text-[var(--color-text-muted)]">
                  {t('setupSkipHint')}
                </span>
              </Show>
              <Show when={step() < 3}>
                <Button variant="secondary" onClick={next} disabled={saving()}>
                  {t('setupSkip')}
                </Button>
              </Show>
              <Show when={step() === 0}>
                <Button variant="primary" onClick={() => void saveLlm()} disabled={saving()}>
                  {t('setupSaveAndNext')}
                </Button>
              </Show>
              <Show when={step() === 1}>
                <Button variant="primary" onClick={() => void saveIm()} disabled={saving()}>
                  {t('setupSaveAndNext')}
                </Button>
              </Show>
              <Show when={step() === 2}>
                <Button variant="primary" onClick={() => void saveSearch()} disabled={saving()}>
                  {t('setupFinish')}
                </Button>
              </Show>
              <Show when={step() === 3}>
                <Button variant="primary" onClick={() => props.onRestartRequest('webim')}>
                  {t('setupRestartNow')}
                </Button>
              </Show>
            </div>
          </div>
        </div>
      </div>
    </div>
  );
};
