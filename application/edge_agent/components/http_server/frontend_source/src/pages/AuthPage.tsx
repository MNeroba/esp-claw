import { createSignal, Show, type Component, type JSX } from 'solid-js';
import { Button } from '../components/ui/Button';
import { TextInput } from '../components/ui/FormField';
import { Logo } from '../components/layout/StatusBar';
import { t } from '../i18n';

type AuthPageProps = {
  ready: boolean;
  configured: boolean;
  error?: string;
  busy?: boolean;
  onSubmit: (password: string, confirmation: string) => Promise<void>;
  onRetry: () => void;
};

export const AuthPage: Component<AuthPageProps> = (props) => {
  const [password, setPassword] = createSignal('');
  const [confirmation, setConfirmation] = createSignal('');
  const [localError, setLocalError] = createSignal('');

  const submit: JSX.EventHandler<HTMLFormElement, SubmitEvent> = (event) => {
    event.preventDefault();
    setLocalError('');
    if (password().length < 12) {
      setLocalError(t('authPasswordLength') as string);
      return;
    }
    if (!props.configured && password() !== confirmation()) {
      setLocalError(t('authPasswordMismatch') as string);
      return;
    }
    void props.onSubmit(password(), confirmation());
    setPassword('');
    setConfirmation('');
  };

  return (
    <div class="min-h-screen flex items-center justify-center p-5 bg-[var(--color-bg)]">
      <section class="w-full max-w-md rounded-xl border border-[var(--color-border-subtle)] bg-[var(--color-bg-card)] p-6 sm:p-8 shadow-xl">
        <div class="mb-6">
          <Logo class="mb-6 h-auto w-32 text-[var(--color-text-primary)]" />
          <h1 class="text-lg font-semibold text-[var(--color-text-primary)]">
            {props.configured ? t('authLoginTitle') : t('authSetupTitle')}
          </h1>
          <p class="mt-2 text-sm leading-6 text-[var(--color-text-secondary)]">
            {props.configured ? t('authLoginDescription') : t('authSetupDescription')}
          </p>
        </div>

        <Show when={props.ready} fallback={
          <div class="space-y-4">
            <p class="text-sm text-[var(--color-text-secondary)]">{t('authChecking')}</p>
            <Button onClick={props.onRetry}>{t('deviceRetry')}</Button>
          </div>
        }>
          <form class="space-y-4" onSubmit={submit}>
            <TextInput
              label={t('authPassword') as string}
              type="password"
              autocomplete={props.configured ? 'current-password' : 'new-password'}
              maxlength={128}
              value={password()}
              onInput={(event) => setPassword(event.currentTarget.value)}
              required
            />
            <Show when={!props.configured}>
              <TextInput
                label={t('authPasswordConfirm') as string}
                type="password"
                autocomplete="new-password"
                maxlength={128}
                value={confirmation()}
                onInput={(event) => setConfirmation(event.currentTarget.value)}
                required
              />
              <p class="text-xs leading-5 text-[var(--color-text-muted)]">{t('authPasswordHint')}</p>
            </Show>
            <Show when={localError() || props.error}>
              <p role="alert" class="text-sm text-[var(--color-danger)]">{localError() || props.error}</p>
            </Show>
            <Button type="submit" variant="primary" class="w-full" disabled={props.busy}>
              {props.busy ? t('authWorking') : props.configured ? t('authLoginButton') : t('authCreateButton')}
            </Button>
          </form>
        </Show>
      </section>
    </div>
  );
};
