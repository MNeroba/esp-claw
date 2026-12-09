import { createContext, createEffect, createSignal, onCleanup } from 'solid-js';
import { t } from '../i18n';
import { requestConfirm } from './confirm';

export type TabId =
  | 'system'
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
  system: false,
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

// Portalled dialogs follow their owning page when a dirty form is kept mounted.
export const RouteActiveContext = createContext<() => boolean>(() => true);

export async function confirmTabSwitch(source?: TabId) {
  if (source ? !isDirty(source) : !anyDirty()) return true;
  return requestConfirm({
    title: t('unsavedTitle'),
    message: t('unsavedKeepDraft'),
    confirmLabel: t('unsavedContinue'),
    cancelLabel: t('unsavedStay'),
  });
}

export async function confirmDiscardDrafts() {
  if (!anyDirty()) return true;
  return requestConfirm({
    title: t('unsavedTitle') as string,
    message: t('discardAllDrafts') as string,
    confirmLabel: t('unsavedDiscard') as string,
    cancelLabel: t('unsavedStay') as string,
    tone: 'danger',
  });
}
