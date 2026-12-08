import { ChevronDown, Copy, LoaderCircle } from 'lucide-solid';
import {
  createEffect,
  createSignal,
  For,
  on,
  onCleanup,
  Show,
  type Component,
  type JSX,
} from 'solid-js';

import {
  createAutomation,
  fetchAutomationSettings,
  fetchCapabilities,
  previewAutomationSchedule,
  updateAutomation,
  type AutomationCompareOp,
  type AutomationDetail,
  type AutomationScheduleKind,
  type AutomationType,
  type CapabilityItem,
} from '../../api/client';
import { t, tf, type TKey } from '../../i18n';
import {
  AUTOMATION_ALLOWED_TOOLS,
  automationSaveErrorText,
  automationToolLabel,
  automationTypeLabel,
  browserTimeZone,
  formatDateTimeMs,
  isAutomationAllowedTool,
  scheduleKindLabel,
  weekdayLabel,
} from '../../utils/automations';
import { Button } from '../ui/Button';
import { Banner } from '../ui/Banner';
import { Modal } from '../ui/Modal';
import { Switch } from '../ui/Switch';
import { SelectInput, TextArea, TextInput } from '../ui/FormField';
import { pushToast } from '../../state/toast';
import { requestConfirm } from '../../state/confirm';
import {
  automationInstruction,
  buildAutomationDefinition,
  buildPreviewDefinition,
  buildSchedule,
  emptyAutomationForm,
  formFromDetail,
  hasFormErrors,
  validateAutomationForm,
  COMPARE_OPS,
  type AutomationForm,
  type AutomationFormErrors,
} from './editorModel';

export type AutomationEditorMode = 'create' | 'edit' | 'duplicate';

type EditorProps = {
  open: boolean;
  mode: AutomationEditorMode;
  loading: boolean;
  detail: AutomationDetail | null;
  onClose: () => void;
  onSaved: (id?: string) => void;
};

type PreviewState = {
  status: 'idle' | 'loading' | 'ready' | 'invalid' | 'error';
  times: number[];
  errorKey?: TKey;
};

type CatalogState = 'idle' | 'loading' | 'ready' | 'error';
type ToolOption = { id: string; label: string };

/** The current firmware reports capability groups; a tool-level catalog may
 *  use one of these keys instead. */
function capabilityCatalogId(item: CapabilityItem): string {
  return item.tool_id ?? item.capability_id ?? item.id ?? item.name ?? item.group_id ?? '';
}

const PREVIEW_DEBOUNCE_MS = 550;
const PREVIEW_COUNT = 5;
const WEEKDAYS = [0, 1, 2, 3, 4, 5, 6] as const;
const TYPE_OPTIONS: AutomationType[] = ['reminder', 'agent_task', 'monitoring', 'capability_task'];
const SCHEDULE_OPTIONS: AutomationScheduleKind[] = ['once', 'daily', 'weekly', 'interval', 'cron'];
const COMPARE_OPTION_KEYS: Record<AutomationCompareOp, TKey> = {
  gt: 'automationsCompareGt',
  lt: 'automationsCompareLt',
  ge: 'automationsCompareGe',
  le: 'automationsCompareLe',
  eq: 'automationsCompareEq',
  ne: 'automationsCompareNe',
};

const FormSection: Component<{
  title: string;
  hint?: string;
  actions?: JSX.Element;
  children: JSX.Element;
}> = (props) => (
  <section class="flex flex-col gap-3 border-b border-[var(--color-border-subtle)] pb-5 last:border-b-0 last:pb-0">
    <div class="flex flex-wrap items-start justify-between gap-3">
      <div class="min-w-0">
        <h3 class="m-0 text-[0.72rem] font-bold uppercase tracking-[0.1em] text-[var(--color-accent-soft)]">
          {props.title}
        </h3>
        <Show when={props.hint}>
          <p class="m-0 mt-1 max-w-2xl text-[0.74rem] leading-snug text-[var(--color-text-muted)]">
            {props.hint}
          </p>
        </Show>
      </div>
      <Show when={props.actions}>
        <div class="flex shrink-0 items-center gap-2">{props.actions}</div>
      </Show>
    </div>
    {props.children}
  </section>
);

function scheduleSignature(form: AutomationForm): string {
  return JSON.stringify([
    form.scheduleKind,
    form.onceAt,
    form.time,
    form.weekdays,
    form.intervalValue,
    form.intervalUnit,
    form.cron,
    form.startAt,
    form.endAt,
    form.maxRuns,
  ]);
}

export const AutomationEditorModal: Component<EditorProps> = (props) => {
  const [form, setForm] = createSignal<AutomationForm>(emptyAutomationForm());
  const [baseline, setBaseline] = createSignal<AutomationForm>(emptyAutomationForm());
  const [errors, setErrors] = createSignal<AutomationFormErrors>({});
  const [attempted, setAttempted] = createSignal(false);
  const [saveError, setSaveError] = createSignal<string | null>(null);
  const [saving, setSaving] = createSignal(false);
  const [advancedOpen, setAdvancedOpen] = createSignal(false);
  const [preview, setPreview] = createSignal<PreviewState>({ status: 'idle', times: [] });
  const [catalog, setCatalog] = createSignal<CapabilityItem[]>([]);
  const [catalogState, setCatalogState] = createSignal<CatalogState>('idle');
  const [deviceTimezone, setDeviceTimezone] = createSignal('');
  let previewSeq = 0;
  let catalogRequested = false;

  const modeTitle = () =>
    props.mode === 'edit'
      ? (t('automationsEditorEditTitle') as string)
      : props.mode === 'duplicate'
        ? (t('automationsEditorDuplicateTitle') as string)
        : (t('automationsEditorCreateTitle') as string);

  const fieldError = (field: keyof AutomationFormErrors): string | undefined => {
    if (!attempted()) return undefined;
    const key = errors()[field];
    return key ? (t(key) as string) : undefined;
  };

  const firstError = (): string | null => {
    if (!attempted()) return null;
    const key = Object.values(errors())[0];
    return key ? (t(key) as string) : null;
  };

  const update = (patch: Partial<AutomationForm>) => {
    const next = { ...form(), ...patch };
    setForm(next);
    setSaveError(null);
    if (attempted()) setErrors(validateAutomationForm(next));
  };

  createEffect(
    on(
      () => [props.open, props.loading, props.detail] as const,
      () => {
        if (!props.open || props.loading) return;
        const detail = props.detail;
        const isCopy = props.mode === 'duplicate';
        const next = detail ? formFromDetail(detail, isCopy) : emptyAutomationForm();
        setForm(next);
        setBaseline(JSON.parse(JSON.stringify(next)) as AutomationForm);
        setErrors({});
        setAttempted(false);
        setSaveError(null);
        setPreview({ status: 'idle', times: [] });
        setAdvancedOpen(next.scheduleKind === 'cron');
      },
    ),
  );

  createEffect(() => {
    if (!props.open) return;
    if (!catalogRequested) {
      catalogRequested = true;
      setCatalogState('loading');
      void fetchCapabilities()
        .then((items) => {
          setCatalog(items);
          setCatalogState('ready');
        })
        .catch(() => {
          // Allow a retry the next time the editor opens.
          catalogRequested = false;
          setCatalogState('error');
        });
    }
    if (!deviceTimezone()) {
      void fetchAutomationSettings()
        .then((settings) => setDeviceTimezone(settings.timezone || ''))
        .catch(() => undefined);
    }
  });

  const toolOptions = (): ToolOption[] => {
    const available = new Set<string>();
    for (const item of catalog()) {
      const id = capabilityCatalogId(item);
      if (isAutomationAllowedTool(id)) available.add(id);
    }
    // Prefer entries confirmed by /api/capabilities, then keep the built-in
    // allowlist as a fallback so the select is never empty on firmware that
    // reports capability groups instead of tool ids.
    const confirmed = AUTOMATION_ALLOWED_TOOLS.filter((id) => available.has(id));
    const fallback = AUTOMATION_ALLOWED_TOOLS.filter((id) => !available.has(id));
    return [...confirmed, ...fallback].map((id) => ({ id, label: automationToolLabel(id) }));
  }
  const selectedTools = () =>
    new Set(
      form()
        .tools.split(',')
        .map((value) => value.trim())
        .filter(Boolean),
    );
  const allToolOptions = (): ToolOption[] => {
    const known = toolOptions();
    const ids = new Set(known.map((tool) => tool.id));
    const unknown = [...selectedTools()]
      .filter((id) => !ids.has(id))
      .map((id) => ({ id, label: id }));
    return [...known, ...unknown];
  };
  const toggleTool = (id: string) => {
    const next = selectedTools();
    if (next.has(id)) next.delete(id);
    else next.add(id);
    update({ tools: Array.from(next).join(',') });
  };
;

  const unsupportedCapability = () => {
    const value = form().capability.trim();
    return value && !isAutomationAllowedTool(value) ? value : '';
  };

  const scheduleHint = () =>
    deviceTimezone()
      ? tf('automationsScheduleTimezoneHintZone', { timezone: deviceTimezone() })
      : (t('automationsScheduleTimezoneHint') as string);

  const previewHint = () => tf('automationsPreviewHint', { timezone: browserTimeZone() });

  createEffect(() => {
    if (!props.open || props.loading) return;
    // Read every schedule field so the effect re-runs when any of them change.
    scheduleSignature(form());
    const definition = buildPreviewDefinition(form());
    const seq = ++previewSeq;
    if (!definition) {
      const { error } = buildSchedule(form());
      setPreview({ status: 'invalid', times: [], errorKey: error ?? undefined });
      return;
    }
    setPreview({ status: 'loading', times: [] });
    const timer = window.setTimeout(() => {
      void previewAutomationSchedule(definition, PREVIEW_COUNT)
        .then((response) => {
          if (seq !== previewSeq) return;
          setPreview({ status: 'ready', times: Array.isArray(response.next) ? response.next : [] });
        })
        .catch(() => {
          if (seq !== previewSeq) return;
          setPreview({ status: 'error', times: [] });
        });
    }, PREVIEW_DEBOUNCE_MS);
    onCleanup(() => window.clearTimeout(timer));
  });

  const toggleWeekday = (day: number) => {
    const set = new Set(form().weekdays);
    if (set.has(day)) set.delete(day);
    else set.add(day);
    update({ weekdays: Array.from(set).sort((a, b) => a - b) });
  };

  const handleSave = async () => {
    setAttempted(true);
    setSaveError(null);
    const built = buildAutomationDefinition(form(), {
      id: props.mode === 'edit' ? props.detail?.id : undefined,
      revision: props.detail?.revision ?? 1,
    });
    setErrors(built.errors);
    if (!built.definition || hasFormErrors(built.errors)) return;
    setSaving(true);
    try {
      if (props.mode === 'edit' && props.detail) {
        await updateAutomation(
          props.detail.id,
          built.definition,
          automationInstruction(form()),
          props.detail.revision,
        );
        pushToast(t('automationsSaved') as string, 'success');
        props.onSaved(props.detail.id);
      } else {
        const created = await createAutomation(built.definition, automationInstruction(form()));
        pushToast(t('automationsSaved') as string, 'success');
        props.onSaved(created.id);
      }
    } catch (error) {
      const message = automationSaveErrorText(error, t('automationsRequestFailed') as string);
      setSaveError(message);
      pushToast(tf('automationsSaveFailed', { error: message }), 'error', 6000);
    } finally {
      setSaving(false);
    }
  };

  const canShowError = () => saveError() ?? firstError();
  const dirty = () => JSON.stringify(form()) !== JSON.stringify(baseline());

  const requestClose = async () => {
    if (saving()) return;
    if (!dirty()) {
      props.onClose();
      return;
    }
    const discard = await requestConfirm({
      title: t('unsavedTitle') as string,
      message: t('unsavedConfirmLeave') as string,
      confirmLabel: t('unsavedDiscard') as string,
      cancelLabel: t('unsavedStay') as string,
      tone: 'danger',
    });
    if (discard) props.onClose();
  };

  return (
    <Modal
      open={props.open}
      onClose={() => void requestClose()}
      title={modeTitle()}
      subtitle={t('automationsEditorSubtitle') as string}
      widthClass="w-full max-w-3xl max-h-[calc(100vh-2rem)]"
      actions={
        <>
          <Button variant="ghost" onClick={() => void requestClose()} disabled={saving()}>
            {t('automationsCancel')}
          </Button>
          <Button
            variant="primary"
            onClick={() => void handleSave()}
            disabled={saving() || props.loading}
          >
            {saving() ? (t('automationsSaving') as string) : (t('automationsSave') as string)}
          </Button>
        </>
      }
    >
      <Show
        when={!props.loading}
        fallback={
          <div class="flex items-center justify-center gap-2 px-5 py-16 text-[0.85rem] text-[var(--color-text-secondary)]">
            <LoaderCircle class="h-4 w-4 animate-spin" />
            {t('automationsEditorLoading')}
          </div>
        }
      >
        <div class="flex flex-col gap-5 p-5">
          <Show when={canShowError()}>
            <Banner kind="error" message={canShowError() ?? undefined} />
          </Show>

          <Show when={props.mode === 'edit' && props.detail}>
            <div class="flex min-w-0 items-center gap-2 rounded-[var(--radius-sm)] border border-[var(--color-border-subtle)] bg-white/[0.02] px-2.5 py-1.5 text-[0.7rem] text-[var(--color-text-muted)]">
              <span class="shrink-0">{t('automationsFieldId') as string}</span>
              <code class="min-w-0 flex-1 truncate font-mono text-[var(--color-text-secondary)]">
                {props.detail!.id}
              </code>
              <button
                type="button"
                class="inline-flex h-6 w-6 shrink-0 items-center justify-center rounded text-[var(--color-text-secondary)] hover:bg-white/[0.06] hover:text-[var(--color-text-primary)]"
                aria-label={t('chatCopy') as string}
                title={t('chatCopy') as string}
                onClick={() => {
                  void navigator.clipboard.writeText(props.detail!.id).then(
                    () => pushToast(t('chatCopied') as string, 'success', 1800),
                    () => undefined,
                  );
                }}
              >
                <Copy class="h-3.5 w-3.5" />
              </button>
            </div>
          </Show>

          <FormSection
            title={t('automationsEditorSectionTask') as string}
            actions={
              <Switch
                checked={form().enabled}
                onChange={(checked) => update({ enabled: checked })}
                label={t('automationsFieldEnabled') as string}
              />
            }
          >
            <div class="grid gap-3 sm:grid-cols-2">
              <TextInput
                label={t('automationsFieldName')}
                value={form().name}
                error={fieldError('name')}
                maxlength={200}
                onInput={(event) => update({ name: event.currentTarget.value })}
              />
              <SelectInput
                label={t('automationsFieldType')}
                value={form().type}
                onChange={(event) => {
                  const type = event.currentTarget.value as AutomationType;
                  // The capability field is only used by these two types; clear
                  // it so a hidden value can never be rejected by the allowlist.
                  const usesCapability =
                    type === 'monitoring' || type === 'capability_task';
                  update(usesCapability ? { type } : { type, capability: '' });
                }}
              >
                <For each={TYPE_OPTIONS}>
                  {(type) => <option value={type}>{automationTypeLabel(type)}</option>}
                </For>
              </SelectInput>
              <TextInput
                full
                label={t('automationsFieldDescription')}
                value={form().description}
                error={fieldError('description')}
                maxlength={400}
                onInput={(event) => update({ description: event.currentTarget.value })}
              />
              <Show when={form().type === 'monitoring' || form().type === 'capability_task'}>
                <div class="flex flex-col gap-1.5 sm:col-span-2">
                  <SelectInput
                    label={t('automationsFieldCapability')}
                    hint={t('automationsFieldCapabilityHint')}
                    value={form().capability}
                    error={fieldError('capability')}
                    onChange={(event) => update({ capability: event.currentTarget.value })}
                  >
                    <option value="">{t('automationsCapabilityNone')}</option>
                    <Show when={unsupportedCapability()}>
                      <option value={unsupportedCapability()}>
                        {tf('automationsCapabilityUnsupportedOption', {
                          tool: unsupportedCapability(),
                        })}
                      </option>
                    </Show>
                    <For each={toolOptions()}>
                      {(tool) => <option value={tool.id}>{tool.label}</option>}
                    </For>
                  </SelectInput>
                  <Show when={unsupportedCapability()}>
                    <p class="m-0 text-[0.75rem] leading-snug text-[var(--color-orange)]">
                      {tf('automationsCapabilityUnsupportedHint', {
                        tool: unsupportedCapability(),
                        allowed: AUTOMATION_ALLOWED_TOOLS.join(', '),
                      })}
                    </p>
                  </Show>
                  <Show when={catalogState() === 'error'}>
                    <p class="m-0 text-[0.72rem] leading-snug text-[var(--color-text-muted)]">
                      {t('automationsCapabilityCatalogError')}
                    </p>
                  </Show>
                </div>
              </Show>
              <TextArea
                full
                label={t('automationsFieldInstruction')}
                hint={t('automationsFieldInstructionHint') as string}
                value={form().instruction}
                error={fieldError('instruction')}
                inputClass="min-h-[150px]"
                onInput={(event) => update({ instruction: event.currentTarget.value })}
              />
            </div>
          </FormSection>

          <FormSection
            title={t('automationsEditorSectionSchedule') as string}
            hint={scheduleHint()}
          >
            <div class="grid gap-3 sm:grid-cols-2">
              <SelectInput
                label={t('automationsFieldScheduleKind')}
                value={form().scheduleKind}
                onChange={(event) =>
                  update({ scheduleKind: event.currentTarget.value as AutomationScheduleKind })
                }
              >
                <For each={SCHEDULE_OPTIONS}>
                  {(kind) => <option value={kind}>{scheduleKindLabel(kind)}</option>}
                </For>
              </SelectInput>

              <Show when={form().scheduleKind === 'once'}>
                <TextInput
                  label={t('automationsFieldOnceAt')}
                  type="datetime-local"
                  value={form().onceAt}
                  error={fieldError('schedule')}
                  onInput={(event) => update({ onceAt: event.currentTarget.value })}
                />
              </Show>

              <Show when={form().scheduleKind === 'daily' || form().scheduleKind === 'weekly'}>
                <TextInput
                  label={t('automationsFieldTime')}
                  type="time"
                  value={form().time}
                  error={fieldError('schedule')}
                  onInput={(event) => update({ time: event.currentTarget.value })}
                />
              </Show>

              <Show when={form().scheduleKind === 'interval'}>
                <div class="grid grid-cols-2 gap-2">
                  <TextInput
                    label={t('automationsFieldIntervalValue')}
                    type="number"
                    min="0"
                    step="any"
                    value={form().intervalValue}
                    error={fieldError('schedule')}
                    onInput={(event) => update({ intervalValue: event.currentTarget.value })}
                  />
                  <SelectInput
                    label={t('automationsFieldIntervalUnit')}
                    value={form().intervalUnit}
                    onChange={(event) =>
                      update({
                        intervalUnit: event.currentTarget.value as AutomationForm['intervalUnit'],
                      })
                    }
                  >
                    <option value="minutes">{t('automationsUnitMinutes')}</option>
                    <option value="hours">{t('automationsUnitHours')}</option>
                    <option value="days">{t('automationsUnitDays')}</option>
                  </SelectInput>
                </div>
              </Show>

              <Show when={form().scheduleKind === 'cron'}>
                <div class="sm:col-span-2">
                  <Banner kind="info" message={t('automationsCronInAdvanced') as string} />
                </div>
              </Show>

              <Show when={form().scheduleKind === 'weekly'}>
                <div class="sm:col-span-2">
                  <label class="mb-1.5 block text-[0.8rem] font-medium text-[var(--color-text-secondary)]">
                    {t('automationsFieldWeekdays')}
                  </label>
                  <div class="flex flex-wrap gap-1.5">
                    <For each={WEEKDAYS}>
                      {(day) => (
                        <button
                          type="button"
                          class={[
                            'min-w-[3rem] rounded-[var(--radius-sm)] border px-2.5 py-1.5 text-[0.76rem] font-medium transition',
                            form().weekdays.includes(day)
                              ? 'border-[var(--color-accent-soft)] bg-[var(--color-accent)]/15 text-[var(--color-text-primary)]'
                              : 'border-[var(--color-border-subtle)] text-[var(--color-text-secondary)] hover:bg-white/[0.04]',
                          ].join(' ')}
                          aria-pressed={form().weekdays.includes(day)}
                          onClick={() => toggleWeekday(day)}
                        >
                          {weekdayLabel(day)}
                        </button>
                      )}
                    </For>
                  </div>
                  <Show when={attempted() && errors().schedule}>
                    <p class="m-0 mt-1 text-[0.75rem] text-[var(--color-danger)]">
                      {t(errors().schedule as TKey)}
                    </p>
                  </Show>
                </div>
              </Show>
            </div>

            <div class="rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] p-3">
              <div class="flex flex-wrap items-center justify-between gap-2">
                <span class="text-[0.78rem] font-semibold text-[var(--color-text-secondary)]">
                  {t('automationsPreviewTitle')}
                </span>
                <Show when={preview().status === 'loading'}>
                  <span class="inline-flex items-center gap-1.5 text-[0.72rem] text-[var(--color-text-muted)]">
                    <LoaderCircle class="h-3.5 w-3.5 animate-spin" />
                    {t('automationsPreviewLoading')}
                  </span>
                </Show>
              </div>
              <Show when={preview().status === 'invalid'}>
                <p class="m-0 mt-2 text-[0.78rem] text-[var(--color-text-muted)]">
                  {t(preview().errorKey ?? 'automationsPreviewUnavailable')}
                </p>
              </Show>
              <Show when={preview().status === 'error'}>
                <p class="m-0 mt-2 text-[0.78rem] text-[var(--color-danger)]">
                  {t('automationsPreviewUnavailable')}
                </p>
              </Show>
              <Show when={preview().status === 'ready'}>
                <Show
                  when={preview().times.length > 0}
                  fallback={
                    <p class="m-0 mt-2 text-[0.78rem] text-[var(--color-text-muted)]">
                      {t('automationsPreviewEmpty')}
                    </p>
                  }
                >
                  <ul class="m-0 mt-2 flex list-none flex-col gap-1 p-0">
                    <For each={preview().times}>
                      {(time) => (
                        <li class="flex items-center gap-2 text-[0.78rem] text-[var(--color-text-primary)]">
                          <span class="h-1 w-1 shrink-0 rounded-full bg-[var(--color-accent-soft)]" />
                          <span class="tabular-nums">{formatDateTimeMs(time, false)}</span>
                        </li>
                      )}
                    </For>
                  </ul>
                </Show>
              </Show>
              <p class="m-0 mt-2 text-[0.68rem] leading-snug text-[var(--color-text-muted)]">
                {previewHint()}
              </p>
            </div>
          </FormSection>

          <FormSection title={t('automationsEditorSectionDelivery') as string}>
            <div class="grid gap-3 sm:grid-cols-2">
              <SelectInput
                label={t('automationsFieldChannel')}
                value={form().channel}
                onChange={(event) =>
                  update({
                    channel: event.currentTarget.value as AutomationForm['channel'],
                  })
                }
              >
                <option value="telegram">{t('automationsChannelTelegram')}</option>
                <option value="web">{t('automationsChannelWeb')}</option>
                <option value="none">{t('automationsChannelNone')}</option>
              </SelectInput>
              <SelectInput
                label={t('automationsFieldPolicy')}
                value={form().policy}
                onChange={(event) =>
                  update({ policy: event.currentTarget.value as AutomationForm['policy'] })
                }
              >
                <option value="always">{t('automationsPolicyAlways')}</option>
                <option value="on_change">{t('automationsPolicyOnChange')}</option>
                <option value="on_error">{t('automationsPolicyOnError')}</option>
                <option value="never">{t('automationsPolicyNever')}</option>
              </SelectInput>
              <Show when={form().channel === 'telegram'}>
                <TextInput
                  full
                  label={t('automationsFieldChatId')}
                  hint={t('automationsFieldChatIdHint') as string}
                  value={form().chatId}
                  error={fieldError('chat')}
                  onInput={(event) => update({ chatId: event.currentTarget.value })}
                />
              </Show>
            </div>
          </FormSection>

          <FormSection
            title={t('automationsEditorSectionLimits') as string}
            hint={t('automationsLimitsHint') as string}
          >
            <div class="grid gap-3 sm:grid-cols-3">
              <TextInput
                label={t('automationsFieldTimeout')}
                type="number"
                min="1"
                max="3600"
                step="1"
                value={form().timeoutSeconds}
                error={fieldError('limits')}
                onInput={(event) => update({ timeoutSeconds: event.currentTarget.value })}
              />
              <TextInput
                label={t('automationsFieldTokenBudget')}
                type="number"
                min="0"
                step="1"
                value={form().tokenBudget}
                onInput={(event) => update({ tokenBudget: event.currentTarget.value })}
              />
              <TextInput
                label={t('automationsFieldMaxOutput')}
                hint={t('automationsFieldMaxOutputHint') as string}
                type="number"
                min="0"
                step="1"
                value={form().maxOutputTokens}
                onInput={(event) => update({ maxOutputTokens: event.currentTarget.value })}
              />
              <TextInput
                label={t('automationsFieldMaxToolCalls')}
                type="number"
                min="0"
                step="1"
                value={form().maxToolCalls}
                onInput={(event) => update({ maxToolCalls: event.currentTarget.value })}
              />
              <TextInput
                label={t('automationsFieldMaxIterations')}
                type="number"
                min="0"
                step="1"
                value={form().maxIterations}
                onInput={(event) => update({ maxIterations: event.currentTarget.value })}
              />
              <TextInput
                label={t('automationsFieldRetries')}
                type="number"
                min="0"
                max="5"
                step="1"
                value={form().retries}
                onInput={(event) => update({ retries: event.currentTarget.value })}
              />
              <div class="sm:col-span-3">
                <SelectInput
                  label={t('automationsFieldMisfire')}
                  hint={t('automationsFieldMisfireHint')}
                  value={form().misfire}
                  onChange={(event) =>
                    update({ misfire: event.currentTarget.value as AutomationForm['misfire'] })
                  }
                >
                  <option value="skip">{t('automationsMisfireSkip')}</option>
                  <option value="run_once">{t('automationsMisfireRunOnce')}</option>
                </SelectInput>
              </div>
            </div>
          </FormSection>

          <section class="flex flex-col gap-3">
            <button
              type="button"
              class="flex w-full items-center justify-between gap-3 rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] bg-white/[0.02] px-3 py-2 text-left transition hover:bg-white/[0.04]"
              aria-expanded={advancedOpen()}
              onClick={() => setAdvancedOpen(!advancedOpen())}
            >
              <span class="min-w-0">
                <span class="block text-[0.78rem] font-semibold text-[var(--color-text-secondary)]">
                  {t('automationsEditorSectionAdvanced')}
                </span>
                <span class="block truncate text-[0.7rem] text-[var(--color-text-muted)]">
                  {t('automationsAdvancedHint')}
                </span>
              </span>
              <ChevronDown
                class={[
                  'h-4 w-4 shrink-0 text-[var(--color-text-muted)] transition-transform',
                  advancedOpen() ? 'rotate-180' : '',
                ].join(' ')}
              />
            </button>

            <Show when={advancedOpen()}>
              <div class="flex flex-col gap-3 rounded-[var(--radius-md)] border border-[var(--color-border-subtle)] p-3">
                <div class="grid gap-3 sm:grid-cols-2">
                  <TextInput
                    full
                    label={t('automationsFieldCron')}
                    hint={t('automationsFieldCronHint') as string}
                    value={form().cron}
                    error={fieldError('schedule')}
                    onInput={(event) => update({ cron: event.currentTarget.value })}
                  />
                  <TextInput
                    label={t('automationsFieldStartAt')}
                    type="datetime-local"
                    value={form().startAt}
                    onInput={(event) => update({ startAt: event.currentTarget.value })}
                  />
                  <TextInput
                    label={t('automationsFieldEndAt')}
                    type="datetime-local"
                    value={form().endAt}
                    onInput={(event) => update({ endAt: event.currentTarget.value })}
                  />
                  <TextInput
                    label={t('automationsFieldMaxRuns')}
                    type="number"
                    min="0"
                    step="1"
                    value={form().maxRuns}
                    error={fieldError('maxRuns')}
                    onInput={(event) => update({ maxRuns: event.currentTarget.value })}
                  />
                  <fieldset class="m-0 min-w-0 border-0 p-0 sm:col-span-2">
                    <legend class="text-[0.8rem] font-medium text-[var(--color-text-secondary)]">
                      {t('automationsFieldTools')}
                    </legend>
                    <p class="m-0 mt-1 text-[0.72rem] leading-snug text-[var(--color-text-muted)]">
                      {t('automationsFieldToolsHint')}
                    </p>
                    <div class="mt-2 grid gap-1.5 sm:grid-cols-2">
                      <For each={allToolOptions()}>
                        {(tool) => {
                          const checked = () => selectedTools().has(tool.id);
                          const known = () => isAutomationAllowedTool(tool.id);
                          return (
                            <label
                              class={[
                                'flex min-w-0 cursor-pointer items-start gap-2 rounded-[var(--radius-sm)] border px-2.5 py-2 transition',
                                checked()
                                  ? 'border-[var(--color-border-strong)] bg-white/[0.04]'
                                  : 'border-[var(--color-border-subtle)] hover:bg-white/[0.02]',
                              ].join(' ')}
                            >
                              <input
                                type="checkbox"
                                class="mt-0.5 h-3.5 w-3.5 shrink-0 accent-[var(--color-accent)]"
                                checked={checked()}
                                onChange={() => toggleTool(tool.id)}
                              />
                              <span class="min-w-0">
                                <span class="block truncate text-[0.78rem] text-[var(--color-text-primary)]">
                                  {known() ? automationToolLabel(tool.id) : tool.id}
                                </span>
                                <span class="block truncate font-mono text-[0.64rem] text-[var(--color-text-muted)]">
                                  {known()
                                    ? tool.id
                                    : (t('automationsToolUnknown') as string)}
                                </span>
                              </span>
                            </label>
                          );
                        }}
                      </For>
                    </div>
                    <Show when={fieldError('tools')}>
                      <p class="m-0 mt-1 text-[0.72rem] text-[var(--color-danger)]">
                        {fieldError('tools')}
                      </p>
                    </Show>
                  </fieldset>
                  <TextArea
                    full
                    label={t('automationsFieldInputJson')}
                    value={form().inputJson}
                    error={fieldError('input')}
                    inputClass="min-h-[110px]"
                    onInput={(event) => update({ inputJson: event.currentTarget.value })}
                  />
                </div>

                <div class="border-t border-[var(--color-border-subtle)] pt-3">
                  <h4 class="m-0 mb-2 text-[0.72rem] font-semibold uppercase tracking-[0.08em] text-[var(--color-text-secondary)]">
                    {t('automationsCompareTitle')}
                  </h4>
                  <div class="grid gap-3 sm:grid-cols-3">
                    <SelectInput
                      label={t('automationsFieldCompareOp')}
                      value={form().compareOp}
                      onChange={(event) =>
                        update({
                          compareOp: event.currentTarget.value as AutomationForm['compareOp'],
                        })
                      }
                    >
                      <option value="">{t('automationsCompareNone')}</option>
                      <For each={COMPARE_OPS}>
                        {(op) => <option value={op}>{t(COMPARE_OPTION_KEYS[op])}</option>}
                      </For>
                    </SelectInput>
                    <TextInput
                      label={t('automationsFieldCompareThreshold')}
                      type="number"
                      step="any"
                      value={form().compareThreshold}
                      error={fieldError('compare')}
                      onInput={(event) => update({ compareThreshold: event.currentTarget.value })}
                    />
                    <TextInput
                      label={t('automationsFieldComparePath')}
                      hint={t('automationsFieldComparePathHint') as string}
                      value={form().comparePath}
                      onInput={(event) => update({ comparePath: event.currentTarget.value })}
                    />
                  </div>
                </div>
              </div>
            </Show>
          </section>
        </div>
      </Show>
    </Modal>
  );
};
