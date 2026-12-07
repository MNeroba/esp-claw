export type OpenCodeGoModel = {
  id: string;
  name: string;
};

type OpenCodeGoModelsResponse = {
  data?: Array<{
    id?: unknown;
    name?: unknown;
    type?: unknown;
  }>;
};

const OPENCODE_GO_MODELS_URL = 'https://opencode.ai/inference/go/v1/models';

export async function fetchOpenCodeGoModels(): Promise<OpenCodeGoModel[]> {
  const response = await fetch(OPENCODE_GO_MODELS_URL, {
    headers: { Accept: 'application/json' },
  });

  if (!response.ok) {
    throw new Error(`OpenCode Go returned HTTP ${response.status}`);
  }

  const payload = (await response.json()) as OpenCodeGoModelsResponse;
  if (!Array.isArray(payload.data)) {
    throw new Error('OpenCode Go returned an unexpected model list');
  }

  const models = new Map<string, OpenCodeGoModel>();
  for (const item of payload.data) {
    if (item.type !== 'chat' || typeof item.id !== 'string' || !item.id.trim()) continue;
    const id = item.id.trim();
    const name = typeof item.name === 'string' && item.name.trim() ? item.name.trim() : id;
    models.set(id, { id, name });
  }

  if (models.size === 0) {
    throw new Error('OpenCode Go did not return any chat models');
  }

  return [...models.values()].sort((left, right) => left.name.localeCompare(right.name));
}
