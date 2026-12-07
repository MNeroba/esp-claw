export type LlmModelOption = {
  id: string;
  name: string;
  supportsTools?: boolean;
  supportsVision?: boolean;
};

type OpenCodeGoModelsResponse = {
  data?: Array<{
    id?: unknown;
    name?: unknown;
    type?: unknown;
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
  }>;
};

const OPENCODE_GO_MODELS_URL = 'https://opencode.ai/inference/go/v1/models';
const OPENROUTER_MODELS_URL = 'https://openrouter.ai/api/v1/models?output_modalities=text';
const OPENROUTER_USER_MODELS_URL = 'https://openrouter.ai/api/v1/models/user?output_modalities=text';

async function fetchModelCatalog<T>(url: string, provider: string, apiKey?: string): Promise<T> {
  const headers: Record<string, string> = { Accept: 'application/json' };
  if (apiKey) headers.Authorization = `Bearer ${apiKey}`;
  const response = await fetch(url, { headers });
  if (!response.ok) {
    throw new Error(`${provider} returned HTTP ${response.status}`);
  }
  return (await response.json()) as T;
}

function normalizedName(name: unknown, id: string): string {
  return typeof name === 'string' && name.trim() ? name.trim() : id;
}

export async function fetchOpenCodeGoModels(): Promise<LlmModelOption[]> {
  const payload = await fetchModelCatalog<OpenCodeGoModelsResponse>(OPENCODE_GO_MODELS_URL, 'OpenCode Go');
  if (!Array.isArray(payload.data)) {
    throw new Error('OpenCode Go returned an unexpected model list');
  }

  const models = new Map<string, LlmModelOption>();
  for (const item of payload.data) {
    if (item.type !== 'chat' || typeof item.id !== 'string' || !item.id.trim()) continue;
    const id = item.id.trim();
    models.set(id, { id, name: normalizedName(item.name, id) });
  }

  if (models.size === 0) {
    throw new Error('OpenCode Go did not return any chat models');
  }
  return [...models.values()].sort((left, right) => left.name.localeCompare(right.name));
}

export async function fetchOpenRouterModels(apiKey?: string): Promise<LlmModelOption[]> {
  const url = apiKey ? OPENROUTER_USER_MODELS_URL : OPENROUTER_MODELS_URL;
  const payload = await fetchModelCatalog<OpenRouterModelsResponse>(url, 'OpenRouter', apiKey);
  if (!Array.isArray(payload.data)) {
    throw new Error('OpenRouter returned an unexpected model list');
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
      supportsVision: inputModalities.includes('image'),
    });
  }

  if (models.size === 0) {
    throw new Error('OpenRouter did not return any compatible chat models');
  }
  return [...models.values()].sort((left, right) => left.name.localeCompare(right.name));
}
