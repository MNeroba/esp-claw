import { createEffect, createSignal, onCleanup } from 'solid-js';
import { t } from '../i18n';
import { requestConfirm } from './confirm';

export type TabId =
  | 'status'
  | 'basic'
  | 'llm'
  | 'im'
  | 'webreq'
  | 'memory'
  | 'webim'
  | 'capabilities'
  | 'skills'
  | 'files'
  | 'automations'
  | 'skillcatalog';

const [dirtyTabs, setDirtyTabs] = createSignal<Record<TabId, boolean>>({
  status: false,
  basic: false,
  llm: false,
  im: false,
  webreq: false,
  memory: false,
  webim: false,
  capabilities: false,
  skills: false,
  files: false,
  automations: false,
  skillcatalog: false,
});

export function isDirty(tab: TabId) {
  return dirtyTabs()[tab];
}

export function anyDirty() {
  return Object.values(dirtyTabs()).some(Boolean);
}

export function markDirty(tab: TabId, dirty: boolean) {
  if (dirtyTabs()[tab] === dirty) return;
  setDirtyTabs({ ...dirtyTabs(), [tab]: dirty });
}

export function dirtySnapshot() {
  return dirtyTabs();
}

export function useDirtyTracker(tab: TabId, dirty: () => boolean) {
  createEffect(() => {
    markDirty(tab, dirty());
  });
  onCleanup(() => {
    markDirty(tab, false);
  });
}

export function installUnsavedGuard() {
  window.addEventListener('beforeunload', (event) => {
    if (!anyDirty()) return;
    event.preventDefault();
    event.returnValue = t('unsavedConfirmReload');
  });
}

export async function confirmTabSwitch() {
  if (!anyDirty()) return true;
  return requestConfirm({
    title: t('unsavedTitle') as string,
    message: t('unsavedConfirmLeave') as string,
    confirmLabel: t('unsavedDiscard') as string,
    cancelLabel: t('unsavedStay') as string,
    tone: 'danger',
  });
}
