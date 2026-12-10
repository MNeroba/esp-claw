import { batch, createEffect, createMemo, createSignal, on, onCleanup, onMount } from 'solid-js';
import { createStore, reconcile, unwrap, type SetStoreFunction } from 'solid-js/store';
import { diffConfigPatch, type AppConfig, type ConfigGroup } from '../api/client';
import {
  appConfig, configGeneration, deviceConnected, ensureConfigGroups, isGroupLoaded,
  reloadConfigGroups, restartRequiredFor, saveConfig,
} from './config';
import { markDirty, type TabId } from './dirty';
import { pushToast } from './toast';
import { mutationErrorText } from '../utils/mutation';
import { t } from '../i18n';

type ConfigTabOptions<T extends object> = {
  tab: TabId;
  groups: ConfigGroup[];
  toForm: (config: Partial<AppConfig>) => T;
  fromForm: (form: T) => Partial<AppConfig>;
  isDirty?: (form: T, baseline: T) => boolean;
  trackDirty?: boolean;
  saveMessage?: () => string;
};

export type ConfigTabApi<T extends object> = {
  form: T;
  setForm: SetStoreFunction<T>;
  dirty: () => boolean;
  loading: () => boolean;
  saving: () => boolean;
  error: () => string | null;
  pendingPatch: () => Partial<AppConfig>;
  restartRequired: () => boolean;
  save: () => Promise<boolean>;
  discard: () => void;
  reload: () => Promise<void>;
};

// Forms contain scalar fields and lists of selected IDs. Copy the underlying
// data, never a Solid store proxy (structuredClone rejects proxies).
function copy<T extends object>(value: T): T {
  return JSON.parse(JSON.stringify(unwrap(value)));
}

function sameField(a: unknown, b: unknown): boolean {
  return a === b || (Array.isArray(a) && Array.isArray(b) &&
    a.length === b.length && a.every((value, i) => value === b[i]));
}

export function createConfigTab<T extends object>(options: ConfigTabOptions<T>): ConfigTabApi<T> {
  const version = configGeneration();
  const allLoaded = () => options.groups.every(isGroupLoaded);
  const initial = options.toForm(appConfig());
  const [form, setForm] = createStore<T>(copy(initial));
  const [baseline, setBaseline] = createSignal<T>(copy(initial));
  const [saving, setSaving] = createSignal(false);
  const [loading, setLoading] = createSignal(!allLoaded());
  const [error, setError] = createSignal<string | null>(null);
  const dirty = createMemo(() => {
    const saved = baseline();
    return options.isDirty ? options.isDirty(form, saved)
      : (Object.keys(saved) as (keyof T)[]).some((key) => !sameField(form[key], saved[key]));
  });
  const pendingPatch = () => diffConfigPatch(options.fromForm(form), options.fromForm(baseline()));

  // Refresh untouched fields against the newest device values. A completed
  // save only acknowledges the snapshot submitted, even if typing continued.
  function rebase(next: T, reference: T) {
    const merged = copy(next);
    for (const key of Object.keys(merged) as (keyof T)[]) {
      if (!sameField(form[key], reference[key])) merged[key] = form[key];
    }
    batch(() => {
      setBaseline(() => copy(next));
      setForm(reconcile(copy(merged)));
    });
  }

  createEffect(on(
    () => allLoaded() ? options.toForm(appConfig()) : undefined,
    (next) => {
      if (next && !saving()) {
        rebase(next, baseline());
        setError(null);
      }
    },
  ));

  async function load(force: boolean) {
    setLoading(true);
    setError(null);
    try {
      await (force ? reloadConfigGroups(options.groups) : ensureConfigGroups(options.groups));
    } catch (err) {
      if (version === configGeneration()) setError((err as Error).message);
    } finally {
      setLoading(false);
    }
  }
  onMount(() => void load(false));

  if (options.trackDirty !== false) {
    createEffect(() => markDirty(options.tab, dirty()));
    onCleanup(() => markDirty(options.tab, false));
  }

  const save = async () => {
    if (saving() || loading() || !allLoaded() || !deviceConnected()) return false;
    const submitted = copy(form);
    const patch = pendingPatch();
    if (Object.keys(patch).length === 0) {
      setForm(reconcile(copy(baseline())));
      return false;
    }
    setSaving(true);
    setError(null);
    try {
      await saveConfig(patch);
      if (version !== configGeneration()) return false;
      rebase(options.toForm(appConfig()), submitted);
      pushToast(options.saveMessage?.() ?? t('saveSuccess'), 'success');
      return true;
    } catch (err) {
      if (version !== configGeneration()) return false;
      const message = mutationErrorText(err, t('saveError') as string);
      setError(message);
      pushToast(message, 'error', 5000);
      throw err;
    } finally {
      setSaving(false);
    }
  };

  return {
    form, setForm, dirty, loading, saving, error, save, pendingPatch,
    restartRequired: () => restartRequiredFor(options.tab),
    discard: () => setForm(reconcile(copy(baseline()))),
    reload: () => load(true),
  };
}
