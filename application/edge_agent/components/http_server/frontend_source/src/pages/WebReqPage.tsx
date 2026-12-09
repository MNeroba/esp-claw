import { createSignal, Show, type Component } from 'solid-js';
import { t } from '../i18n';
import type { AppConfig } from '../api/client';
import { createConfigTab } from '../state/configTab';
import { TabShell } from '../components/layout/TabShell';
import { PageHeader } from '../components/ui/PageHeader';
import { StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { TextArea, TextInput } from '../components/ui/FormField';
import { appCapabilities } from '../state/config';
import { SearchFields, type SearchConfig } from '../components/system/SearchFields';
import { SavePanel } from '../components/ui/SavePanel';
import { Banner } from '../components/ui/Banner';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';

type WebReqForm = SearchConfig & {
  search_http_allowlist: string;
  mcp_policy: string;
};

export const WebReqPage: Component<{ onRestartRequest: () => void }> = (props) => {
  const tab = createConfigTab<WebReqForm>({
    tab: 'webreq',
    groups: ['search', 'mcp'],
    toForm: (config: Partial<AppConfig>) => ({
      search_provider: config.search_provider ?? 'tavily',
      search_brave_key: config.search_brave_key ?? '',
      search_tavily_key: config.search_tavily_key ?? '',
      search_http_allowlist: config.search_http_allowlist ?? '',
      mcp_policy: config.mcp_policy ?? '',
    }),
    fromForm: (form) => ({
      search_provider: form.search_provider,
      search_brave_key: form.search_brave_key.trim(),
      search_tavily_key: form.search_tavily_key.trim(),
      search_http_allowlist: form.search_http_allowlist.trim(),
      mcp_policy: form.mcp_policy.trim(),
    }),
  });
  const [confirmOpen, setConfirmOpen] = createSignal(false);

  const handleSave = async () => {
    if (await tab.save() && tab.restartRequired()) setConfirmOpen(true);
  };

  return (
    <TabShell>
      <PageHeader title={t('navWebReq') as string} />
      <Show when={tab.error()}>
        <div class="px-5 pt-4">
          <Banner kind="error" message={tab.error() ?? undefined} />
        </div>
      </Show>
      <div class="divide-y divide-[var(--color-border-subtle)] mt-2">
        <StaticConfigBlock title={t('sectionWebReqSearch') as string}>
          <div class="grid gap-3 sm:grid-cols-2 pt-2">
            <SearchFields form={tab.form} onChange={(field, value) => tab.setForm(field, value)} />
          </div>
        </StaticConfigBlock>
        <StaticConfigBlock title={t('sectionWebReqNetwork') as string}>
          <div class="pt-2">
            <TextInput
              full
              label={t('webreqHttpAllowlist')}
              placeholder={t('webreqHttpAllowlistPlaceholder') as string}
              value={tab.form.search_http_allowlist}
              onInput={(event) => tab.setForm('search_http_allowlist', event.currentTarget.value)}
            />
          </div>
          <p class="text-[0.78rem] text-[var(--color-text-muted)] m-0 pt-3">
            {t('webreqHttpAllowlistNote')}
          </p>
        </StaticConfigBlock>
        <Show when={appCapabilities().some(item => item.group_id === 'cap_mcp_client')}>
          <StaticConfigBlock title={t('mcpPolicyTitle')}>
            <div class="pt-2">
              <TextArea full rows={4} maxLength={319}
                label={t('mcpPolicyLabel')}
                placeholder="http://server.local:18791|mcp|read_status,search"
                value={tab.form.mcp_policy}
                disabled={tab.loading() || tab.saving()}
                onInput={(event) => tab.setForm('mcp_policy', event.currentTarget.value)}
              />
            </div>
            <p class="m-0 pt-3 text-[0.78rem] leading-relaxed text-[var(--color-text-secondary)]">
              {t('mcpPolicyHint')}
            </p>
          </StaticConfigBlock>
        </Show>
      </div>
      <SavePanel
        dirty={tab.dirty()}
        loading={tab.loading()}
        saving={tab.saving()}
        onSave={() => handleSave().catch(() => undefined)}
        onDiscard={tab.discard}
        restartRequired={tab.restartRequired()}
      />
      <RestartConfirmModal
        open={confirmOpen()}
        onClose={() => setConfirmOpen(false)}
        onConfirm={() => {
          setConfirmOpen(false);
          props.onRestartRequest();
        }}
        subtitle={t('restartHint') as string}
      />
    </TabShell>
  );
};
