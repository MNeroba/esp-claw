export type ExternalLinkPair = {
  docsUrl: string;
  consoleUrl: string;
};

const PROVIDER_LINKS: Record<string, ExternalLinkPair> = {
  opencode_go: {
    docsUrl: 'https://opencode.ai/docs/console/go/',
    consoleUrl: 'https://opencode.ai/console',
  },
  openrouter: {
    docsUrl: 'https://openrouter.ai/docs/quickstart',
    consoleUrl: 'https://openrouter.ai/settings/keys',
  },
};

export const TAVILY_API_KEY_URL = 'https://app.tavily.com/';
export const BRAVE_API_KEY_URL = 'https://api-dashboard.search.brave.com/app/keys';

export function getProviderLinks(key: string): ExternalLinkPair | undefined {
  return PROVIDER_LINKS[key];
}
