import { tf } from '../i18n';

export type LlmModelOption = {
  id: string;
  name: string;
  supportsTools?: boolean;
  supportsVision?: boolean;
  supportsReasoning?: boolean;
  /** Empty when the provider exposes reasoning but no per-model effort list. */
  reasoningEfforts?: string[];
};

type OpenCodeGoModelsResponse = {
  data?: Array<{
    id?: unknown;
    name?: unknown;
    type?: unknown;
    modalities?: { input?: unknown };
    capabilities?: {
      tools?: { supported?: unknown };
      reasoning?: { supported?: unknown; effort?: unknown };
    };
  }>;
};

type OpenRouterModelsResponse = {
  data?: Array<{
    id?: unknown;
    name?: unknown;
    endpoints?: unknown;
    supported_parameters?: unknown;
    architecture?: {
      input_modalities?: unknown;
      output_modalities?: unknown;
    };
    capabilities?: {
      reasoning?: { supported?: unknown; effort?: unknown };
    };
  }>;
};

const OPENCODE_GO_MODELS_URL = 'https://opencode.ai/inference/go/v1/models';
const OPENROUTER_MODELS_URL = 'https://openrouter.ai/api/v1/models?output_modalities=text';
const OPENROUTER_USER_MODELS_URL = 'https://openrouter.ai/api/v1/models/user?output_modalities=text';

async function fetchModelCatalog<T>(url: string, provider: string, apiKey?: string): Promise<T> {
  const headers: Record<string, string> = { Accept: 'application/json' };
  if (apiKey) headers.Authorization = `Bearer ${apiKey}`;
  let response: Response;
  try {
    response = await fetch(url, { headers });
  } catch {
    throw new Error(tf('modelCatalogUnavailable', { provider }));
  }
  if (!response.ok) {
    throw new Error(`${provider} · HTTP ${response.status}`);
  }
  try {
    return (await response.json()) as T;
  } catch {
    throw new Error(tf('modelCatalogInvalid', { provider }));
  }
}

function normalizedName(name: unknown, id: string): string {
  return typeof name === 'string' && name.trim() ? name.trim() : id;
}

function includesImage(modalities: unknown): boolean {
  return Array.isArray(modalities) && modalities.some((value) =>
    typeof value === 'string' && (value === 'image' || value.startsWith('image/')),
  );
}

function reasoningEfforts(value: unknown): string[] | undefined {
  if (!Array.isArray(value)) return undefined;
  return [...new Set(value.filter((item): item is string =>
    typeof item === 'string' && /^[a-z][a-z0-9_-]*$/i.test(item),
  ))];
}

export async function fetchOpenCodeGoModels(): Promise<LlmModelOption[]> {
  const payload = await fetchModelCatalog<OpenCodeGoModelsResponse>(OPENCODE_GO_MODELS_URL, 'OpenCode Go');
  if (!Array.isArray(payload.data)) {
    throw new Error(tf('modelCatalogInvalid', { provider: 'OpenCode Go' }));
  }

  const models = new Map<string, LlmModelOption>();
  for (const item of payload.data) {
    if (item.type !== 'chat' || typeof item.id !== 'string' || !item.id.trim()) continue;
    const id = item.id.trim();
    const capabilities = item.capabilities;
    const reasoning = capabilities?.reasoning;
    const efforts = reasoningEfforts(reasoning?.effort);
    models.set(id, {
      id,
      name: normalizedName(item.name, id),
      supportsTools: typeof capabilities?.tools?.supported === 'boolean'
        ? capabilities.tools.supported
        : undefined,
      supportsVision: includesImage(item.modalities?.input),
      supportsReasoning: typeof reasoning?.supported === 'boolean' ? reasoning.supported : undefined,
      reasoningEfforts: efforts,
    });
  }

  if (models.size === 0) {
    throw new Error(tf('modelCatalogEmpty', { provider: 'OpenCode Go' }));
  }
  return [...models.values()].sort((left, right) => left.name.localeCompare(right.name));
}

export async function fetchOpenRouterModels(apiKey?: string): Promise<LlmModelOption[]> {
  const url = apiKey ? OPENROUTER_USER_MODELS_URL : OPENROUTER_MODELS_URL;
  const payload = await fetchModelCatalog<OpenRouterModelsResponse>(url, 'OpenRouter', apiKey);
  if (!Array.isArray(payload.data)) {
    throw new Error(tf('modelCatalogInvalid', { provider: 'OpenRouter' }));
  }

  const models = new Map<string, LlmModelOption>();
  for (const item of payload.data) {
    if (typeof item.id !== 'string' || !item.id.trim()) continue;
    if (!Array.isArray(item.endpoints) || !item.endpoints.includes('/api/v1/chat/completions')) continue;

    const inputModalities = Array.isArray(item.architecture?.input_modalities)
      ? item.architecture.input_modalities
      : [];
    const outputModalities = Array.isArray(item.architecture?.output_modalities)
      ? item.architecture.output_modalities
      : [];
    if (!inputModalities.includes('text') || !outputModalities.includes('text')) continue;

    const id = item.id.trim();
    const supportedParameters = Array.isArray(item.supported_parameters)
      ? item.supported_parameters
      : [];
    models.set(id, {
      id,
      name: normalizedName(item.name, id),
      supportsTools: supportedParameters.includes('tools'),
      supportsVision: includesImage(inputModalities),
      supportsReasoning: supportedParameters.includes('reasoning') ||
        supportedParameters.includes('reasoning_effort'),
      // OpenRouter's catalog reports whether reasoning is accepted, but not
      // the levels each routed provider supports; keep the UI on Auto there.
      reasoningEfforts: [],
    });
  }

  if (models.size === 0) {
    throw new Error(tf('modelCatalogEmpty', { provider: 'OpenRouter' }));
  }
  return [...models.values()].sort((left, right) => left.name.localeCompare(right.name));
}
